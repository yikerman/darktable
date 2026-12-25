find_package(TIFF REQUIRED)
find_package(JPEG REQUIRED)
find_package(PNG 1.6.45 REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LCMS2 REQUIRED IMPORTED_TARGET lcms2)
pkg_check_modules(EXIV2 REQUIRED IMPORTED_TARGET exiv2)
set(dt_features_opencl_unpack_f16 cl_half)
set(dt_features_opencl_unpack_f16_plane cl_half)
set(dt_features_vulkan_unpack_f16 vk_float16)
set(dt_features_vulkan_unpack_f16_plane vk_float16)
set(dt_features_vulkan_unpack_u8 vk_int8)
set(dt_features_vulkan_unpack_rgbe vk_int8)
dt_halide_kernels(${DT_SRC}/halide/input.cc unpack_f16 unpack_f16_plane unpack_f32 unpack_u8 unpack_u16 unpack_rgbe)

add_library(dt_input_image STATIC ${DT_SRC}/imageio/input.cc)
target_link_libraries(dt_input_image PUBLIC dt_grid dt_source
  PRIVATE PkgConfig::LCMS2 PkgConfig::EXIV2 dt_hl_reorient_cpu dt_hl_hdr_to_hdr_cpu
          dt_hl_restore_alpha_cpu dt_hl_unpack_f16_cpu dt_hl_unpack_f16_plane_cpu dt_hl_unpack_f32_cpu
          dt_hl_unpack_u8_cpu dt_hl_unpack_u16_cpu)

function(dt_decoder name priority)
  target_sources(dt_input_image PRIVATE "${DT_SRC}/imageio/decoders/${name}.cc")
  target_link_libraries(dt_input_image PRIVATE ${ARGN})
  set_property(TARGET dt_input_image APPEND PROPERTY DT_DECODERS "${priority}_${name}")
endfunction()

dt_decoder(jpeg 10 JPEG::JPEG)
dt_decoder(png 10 PNG::PNG)
dt_decoder(netpbm 10)
dt_decoder(qoi 10)
dt_decoder(rgbe 10 dt_hl_unpack_rgbe_cpu)
dt_decoder(tiff 30 TIFF::TIFF)
file(GLOB decoder_fragments CONFIGURE_DEPENDS "${DT_SRC}/imageio/decoders/*.cmake")
foreach(fragment IN LISTS decoder_fragments)
  include("${fragment}")
endforeach()

# specific camera containers can share a TIFF signature. choose once by priority.
get_property(decoders TARGET dt_input_image PROPERTY DT_DECODERS)
list(SORT decoders COMPARE NATURAL)
set(entries "")
foreach(entry IN LISTS decoders)
  string(REGEX REPLACE "^[0-9]+_" "" name "${entry}")
  string(APPEND entries
    "  extern const decoder ${name}_decoder;\n  if(${name}_decoder.matches(bytes)) return ${name}_decoder;\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/decoders.cc" CONTENT
"#include \"imageio/decoders/decoder.h\"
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
dt_test(INPUT ${DT_TESTS}/INPUT/decode.cc dt_input_image TIFF::TIFF PkgConfig::LCMS2)
