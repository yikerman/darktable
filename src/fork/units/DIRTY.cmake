add_library(dt_document STATIC ${DT_SRC}/develop/session_store.cc)
target_link_libraries(dt_document PUBLIC dt_revision dt_session)
dt_test(DIRTY ${DT_TESTS}/DIRTY/saves.cc dt_document dt_action dt_facts)
