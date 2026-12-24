add_library(dt_cpu STATIC ${DT_SRC}/develop/render/evaluate.cc)
target_link_libraries(dt_cpu PUBLIC dt_prepare dt_point dt_cover dt_secondary)
dt_test(CPU ${DT_TESTS}/CPU/stack.cc dt_cpu)
