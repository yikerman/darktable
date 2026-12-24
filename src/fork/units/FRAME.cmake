dt_halide_kernels(${DT_SRC}/halide/colorspaces.cc frame_rgb)

add_library(dt_frame STATIC ${DT_SRC}/develop/render/frame_output.cc)
target_link_libraries(dt_frame PUBLIC dt_cpu PRIVATE dt_hl_frame_rgb_cpu)
dt_test(FRAME ${DT_TESTS}/FRAME/frame.cc dt_frame)
