add_library(dt_switch STATIC ${DT_SRC}/views/edit_switch.cc)
target_link_libraries(dt_switch PUBLIC dt_document dt_action)
dt_test(SWITCH ${DT_TESTS}/SWITCH/navigation.cc dt_switch)
