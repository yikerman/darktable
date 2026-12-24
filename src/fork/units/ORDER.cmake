add_library(dt_order STATIC ${DT_SRC}/develop/edit_order.cc)
target_link_libraries(dt_order PUBLIC dt_fields)
dt_test(ORDER ${DT_TESTS}/ORDER/order.cc dt_order)
