add_library(dt_order STATIC ${DT_SRC}/develop/edit_order.cc)
dt_test(ORDER ${DT_TESTS}/ORDER/order.cc dt_order)
