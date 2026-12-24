dt_halide_kernels(${DT_SRC}/halide/pack.cc pack_u8 pack_u16)
add_library(dt_file STATIC ${DT_SRC}/imageio/edited_export.cc)
target_link_libraries(dt_file PUBLIC dt_pin dt_frame dt_input_image
  PRIVATE dt_hl_pack_u8_cpu dt_hl_pack_u16_cpu TIFF::TIFF PkgConfig::LCMS2)
dt_test(FILE ${DT_TESTS}/FILE/delivery.cc dt_file TIFF::TIFF)
