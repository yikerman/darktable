add_library(dt_cpu STATIC ${DT_SRC}/develop/render/evaluate.cc ${DT_SRC}/develop/render/photo.cc)
target_link_libraries(dt_cpu PUBLIC dt_prepare dt_point dt_cover dt_secondary dt_sensor dt_analysis dt_support dt_frame PRIVATE dt_material dt_operations)
dt_test(CPU ${DT_TESTS}/CPU/stack.cc dt_cpu)
