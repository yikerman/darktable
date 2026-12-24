add_library(dt_budget STATIC ${DT_SRC}/develop/render/lifetime.cc)
target_link_libraries(dt_budget PUBLIC dt_queue dt_buffer)
dt_test(BUDGET ${DT_TESTS}/BUDGET/lifetime.cc dt_budget)
