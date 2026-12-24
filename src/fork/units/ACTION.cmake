add_library(dt_action STATIC ${DT_SRC}/control/edit_action.cc)
target_link_libraries(dt_action PUBLIC dt_order dt_field dt_session dt_events)
dt_test(ACTION ${DT_TESTS}/ACTION/commands.cc dt_action)
