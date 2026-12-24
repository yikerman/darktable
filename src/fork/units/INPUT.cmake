find_package(TIFF REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LCMS2 REQUIRED IMPORTED_TARGET lcms2)
set(dt_features_vulkan_unpack_u8 vk_int8)
dt_halide_kernels(${DT_SRC}/halide/input.cc unpack_f32 unpack_u8 unpack_u16)

add_library(dt_input_image STATIC ${DT_SRC}/imageio/input.cc)
target_link_libraries(dt_input_image PUBLIC dt_grid dt_source
  PRIVATE TIFF::TIFF PkgConfig::LCMS2 dt_hl_reorient_cpu
          dt_hl_unpack_f32_cpu dt_hl_unpack_u8_cpu dt_hl_unpack_u16_cpu)
dt_test(INPUT ${DT_TESTS}/INPUT/decode.cc dt_input_image TIFF::TIFF PkgConfig::LCMS2)
