add_library(dt_point STATIC ${DT_SRC}/develop/render/point.cc)
target_link_libraries(dt_point PUBLIC dt_buffer dt_field
  PRIVATE dt_hl_exposure_cpu dt_hl_colorcontrast_cpu dt_hl_rgb_to_lab_cpu dt_hl_lab_to_rgb_cpu)
dt_test(POINT ${DT_TESTS}/POINT/point.cc dt_point)
