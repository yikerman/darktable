dt_halide_kernels(${DT_SRC}/halide/colorspaces.cc frame_rgb)
add_library(dt_frame STATIC ${DT_SRC}/develop/render/frame_output.cc ${DT_SRC}/develop/render/delivery.cc)
target_link_libraries(dt_frame PUBLIC dt_prepare dt_point PRIVATE dt_input_image PkgConfig::LCMS2
  dt_hl_frame_rgb_cpu dt_hl_hdr_to_hdr_cpu dt_hl_gamut_flags_cpu dt_hl_restore_alpha_cpu
  dt_hl_ink_fraction_cpu dt_hl_sigmoid_ratio_cpu dt_hl_pack_u8_cpu dt_hl_pack_u16_cpu)
dt_test(FRAME ${DT_TESTS}/FRAME/frame.cc dt_cpu)
