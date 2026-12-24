dt_halide_kernels(${DT_SRC}/halide/blend_coverage.cc blend_threshold)

add_library(dt_cover STATIC ${DT_SRC}/develop/render/coverage.cc)
target_link_libraries(dt_cover PUBLIC dt_buffer PRIVATE
  dt_hl_blend_fill_cpu dt_hl_blend_threshold_cpu dt_hl_blend_opacity_cpu
  dt_hl_mask_combine_cpu dt_hl_blend_scene_cpu)
dt_test(COVER ${DT_TESTS}/COVER/coverage.cc dt_cover dt_hl_exposure_cpu)
