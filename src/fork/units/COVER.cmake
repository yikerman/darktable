dt_halide_kernels(${DT_SRC}/halide/blend_coverage.cc blend_threshold)
dt_halide_kernels(${DT_SRC}/halide/draw_mask.cc mask_ellipse mask_gradient mask_stroke)

add_library(dt_shape STATIC ${DT_SRC}/develop/masks/shape.cc)
add_library(dt_cover STATIC ${DT_SRC}/develop/render/coverage.cc ${DT_SRC}/develop/masks/draw.cc)
target_link_libraries(dt_cover PUBLIC dt_buffer dt_point dt_shape)
dt_device_kernels(dt_cover blend_fill blend_opacity blend_scene blend_threshold blend_mask_rgb blend_mask_lab
                  blend_display blend_lab
                  mask_combine mask_tone mask_blur mask_feather mask_ellipse mask_gradient mask_stroke
                  scharr detail_mask)
dt_test(COVER ${DT_TESTS}/COVER/coverage.cc dt_cover dt_hl_exposure_cpu)
