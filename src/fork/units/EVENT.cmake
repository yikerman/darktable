add_library(dt_events STATIC ${DT_SRC}/control/edit_events.cc)
dt_test(EVENT ${DT_TESTS}/EVENT/events.cc dt_events)
