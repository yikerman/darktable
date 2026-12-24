add_library(dt_secondary STATIC ${DT_SRC}/develop/render/secondary.cc)
target_link_libraries(dt_secondary PUBLIC dt_prepare dt_point PRIVATE dt_hl_overlay_cpu)
dt_test(NESTED ${DT_TESTS}/NESTED/layers.cc dt_cpu dt_revision)
