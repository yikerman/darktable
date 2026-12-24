add_library(dt_session STATIC ${DT_SRC}/develop/session.cc)
dt_test(SESSION ${DT_TESTS}/SESSION/history.cc dt_session)
