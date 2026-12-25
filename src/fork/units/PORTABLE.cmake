add_library(dt_portable STATIC ${DT_SRC}/common/portable.cc)
target_link_libraries(dt_portable PUBLIC dt_revision dt_facts)
dt_test(PORTABLE ${DT_TESTS}/PORTABLE/snapshot.cc dt_portable)
