dt_halide_kernels(${DT_SRC}/halide/support.cc clone_patch seeded_noise)
add_library(dt_support STATIC ${DT_SRC}/develop/render/support.cc)
target_link_libraries(dt_support PUBLIC dt_spatial PRIVATE
  dt_hl_blurs_convolve_cpu dt_hl_clone_patch_cpu dt_hl_seeded_noise_cpu)
dt_test(SUPPORT ${DT_TESTS}/SUPPORT/windows.cc dt_support dt_codec)
