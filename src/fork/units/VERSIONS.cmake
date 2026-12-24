add_library(dt_versions STATIC ${DT_SRC}/common/catalog_source.cc)
target_link_libraries(dt_versions PUBLIC dt_store dt_source dt_events)
dt_test(VERSIONS ${DT_TESTS}/VERSIONS/versions.cc dt_versions)
