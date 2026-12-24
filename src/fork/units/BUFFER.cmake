add_library(dt_buffer STATIC ${DT_SRC}/develop/render/buffer.cc)
target_link_libraries(dt_buffer PUBLIC Halide::Runtime)
dt_test(BUFFER ${DT_TESTS}/BUFFER/view.cc dt_buffer dt_hl_exposure_cpu)
