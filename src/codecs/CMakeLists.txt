add_library(dt_camera_facts STATIC camera_facts.cc geotags.cc lens_correction.cc)
target_link_libraries(dt_camera_facts PRIVATE dt_geo dt_grid PkgConfig::EXIV2 PkgConfig::GLIB)

add_library(dt_material STATIC render_assets.cc)
target_link_libraries(dt_material PUBLIC dt_source dt_buffer PRIVATE dt_hl_invalid_coverage_cpu PkgConfig::GLIB)

add_library(dt_input_image STATIC input.cc dng_profile.cc camera_matrices.cc)
target_link_libraries(dt_input_image PUBLIC dt_grid dt_source dt_target
  PRIVATE dt_camera_facts PkgConfig::LCMS2 PkgConfig::EXIV2 PkgConfig::GLIB dt_hl_reorient_cpu dt_hl_hdr_to_hdr_cpu
          dt_hl_primaries_cpu dt_hl_lab_to_rgb_cpu dt_hl_sdr_to_rgb_cpu
          dt_hl_restore_alpha_cpu dt_hl_unpack_f16_cpu dt_hl_unpack_f16_plane_cpu dt_hl_unpack_f32_cpu
          dt_hl_unpack_u8_cpu dt_hl_unpack_u16_cpu dt_hl_bound_samples_cpu)

add_library(dt_output_tags STATIC output_tags.cc)
target_link_libraries(dt_output_tags PUBLIC dt_buffer dt_target PRIVATE dt_input_image)

add_library(dt_encoders STATIC encoders/encoder.cc encoders/metadata.cc export_metadata.cc)
target_link_libraries(dt_encoders PUBLIC dt_buffer dt_target dt_queue PRIVATE dt_output_tags dt_geo PkgConfig::GLIB PkgConfig::EXIV2
  dt_hl_pq_light_u8_cpu dt_hl_pq_light_u16_cpu dt_hl_pq_light_f32_cpu
  dt_hl_layer_u8_cpu dt_hl_layer_u16_cpu dt_hl_layer_f16_cpu dt_hl_layer_f32_cpu)

# decoders/NAME.cc with its const decoder NAME_decoder. the lowest priority asks first,
# because specific camera containers can share a TIFF signature
function(dt_decoder name priority)
  target_sources(dt_input_image PRIVATE decoders/${name}.cc)
  target_link_libraries(dt_input_image PRIVATE ${ARGN})
  set_property(TARGET dt_input_image APPEND PROPERTY DT_DECODERS "${priority}_${name}")
endfunction()

# encoders/NAME.cc with its const encoder NAME_encoder for export_format::NAME
function(dt_encoder name)
  target_sources(dt_encoders PRIVATE encoders/${name}.cc)
  target_link_libraries(dt_encoders PRIVATE ${ARGN})
  set_property(TARGET dt_encoders APPEND PROPERTY DT_ENCODERS "${name}")
endfunction()

dt_decoder(jpeg 10 JPEG::JPEG)
dt_decoder(png 10 PNG::PNG)
dt_decoder(netpbm 10)
dt_decoder(qoi 10)
dt_decoder(rgbe 10 dt_hl_unpack_rgbe_cpu)
dt_decoder(tiff 30 TIFF::TIFF)

dt_encoder(tiff TIFF::TIFF)
dt_encoder(png PNG::PNG)
dt_encoder(jpeg JPEG::JPEG)
dt_encoder(ppm dt_hl_ppm_rgb_cpu)
dt_encoder(pfm dt_hl_pfm_rgb_cpu)

dt_fragments()

get_property(decoders TARGET dt_input_image PROPERTY DT_DECODERS)
list(SORT decoders COMPARE NATURAL)
set(entries "")
foreach(entry IN LISTS decoders)
  string(REGEX REPLACE "^[0-9]+_" "" name "${entry}")
  string(APPEND entries
    "  extern const decoder ${name}_decoder;\n  if(${name}_decoder.matches(bytes)) return ${name}_decoder;\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/decoders.cc" CONTENT
"#include \"codecs/decoders/decoder.h\"
#include <stdexcept>
namespace dt
{
const decoder &select_decoder(encoded_bytes bytes)
{
@entries@  throw std::invalid_argument(\"no decoder for this source\");
}
}
" @ONLY)
target_sources(dt_input_image PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/decoders.cc")

get_property(encoders TARGET dt_encoders PROPERTY DT_ENCODERS)
set(entries "")
foreach(name IN LISTS encoders)
  string(APPEND entries
    "    case export_format::${name}: { extern const encoder ${name}_encoder; return &${name}_encoder; }\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/encoders.cc" CONTENT
"#include \"codecs/encoders/encoder.h\"
namespace dt
{
const encoder *find_encoder(export_format format)
{
  switch(format)
  {
@entries@    default: return nullptr;
  }
}
}
" @ONLY)
target_sources(dt_encoders PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/encoders.cc")
