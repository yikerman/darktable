add_library(dt_retention STATIC ${DT_SRC}/common/retention.cc)
target_link_libraries(dt_retention PUBLIC dt_document dt_style dt_pin)
dt_test(KEEP ${DT_TESTS}/KEEP/roots.cc dt_retention dt_portable)
