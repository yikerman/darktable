find_package(PkgConfig REQUIRED)
find_package(PNG 1.6.45 REQUIRED)
find_package(JPEG REQUIRED)

add_library(dt_file STATIC ${DT_SRC}/imageio/edited_export.cc ${DT_SRC}/imageio/encoders/metadata.cc)
target_link_libraries(dt_file PUBLIC dt_pin dt_cpu dt_dispatch dt_input_image PRIVATE PkgConfig::GLIB
  dt_hl_pq_light_u8_cpu dt_hl_pq_light_u16_cpu dt_hl_pq_light_f32_cpu)

# Each optional codec fragment contributes a checked pair of entry points.
function(dt_encoder name)
  target_sources(dt_file PRIVATE "${DT_SRC}/imageio/encoders/${name}.cc")
  target_link_libraries(dt_file PRIVATE ${ARGN})
  set_property(TARGET dt_file APPEND PROPERTY DT_ENCODERS "${name}")
endfunction()

dt_encoder(tiff TIFF::TIFF)
dt_encoder(png PNG::PNG)
dt_encoder(jpeg JPEG::JPEG)
dt_encoder(ppm dt_hl_ppm_rgb_cpu)
dt_encoder(pfm dt_hl_pfm_rgb_cpu)

file(GLOB codec_fragments CONFIGURE_DEPENDS "${DT_SRC}/imageio/encoders/*.cmake")
foreach(fragment IN LISTS codec_fragments)
  include("${fragment}")
endforeach()

get_property(codecs TARGET dt_file PROPERTY DT_ENCODERS)
set(entries "")
foreach(name IN LISTS codecs)
  string(APPEND entries
    "    case export_format::${name}: { extern const encoder ${name}_encoder; return &${name}_encoder; }\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/encoders.cc" CONTENT
"#include \"imageio/encoders/encoder.h\"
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
target_sources(dt_file PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/encoders.cc")

set(dt_features_vulkan_pq_light_u8 vk_int8)
dt_halide_kernels(${DT_SRC}/halide/pack.cc ppm_rgb pfm_rgb pq_light_u8 pq_light_u16 pq_light_f32)
dt_test(FILE ${DT_TESTS}/FILE/delivery.cc dt_file TIFF::TIFF)
