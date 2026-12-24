dt_halide_kernels(${DT_SRC}/halide/blend_coverage.cc blend_threshold)

add_library(dt_cover STATIC ${DT_SRC}/develop/render/coverage.cc)
target_link_libraries(dt_cover PUBLIC dt_buffer)
dt_device_kernels(dt_cover blend_fill blend_opacity blend_scene blend_threshold mask_combine)
dt_test(COVER ${DT_TESTS}/COVER/coverage.cc dt_cover dt_hl_exposure_cpu)
