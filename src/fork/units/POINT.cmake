add_library(dt_point STATIC ${DT_SRC}/develop/render/point.cc)
target_link_libraries(dt_point PUBLIC dt_buffer dt_field)
dt_device_kernels(dt_point exposure colorcontrast rgb_to_lab lab_to_rgb)
dt_test(POINT ${DT_TESTS}/POINT/point.cc dt_point)
