add_library(dt_refs STATIC ${DT_SRC}/common/revision_refs.cc)
target_link_libraries(dt_refs PUBLIC dt_order dt_source)
dt_test(CLOSURE ${DT_TESTS}/CLOSURE/resolve.cc dt_refs)
