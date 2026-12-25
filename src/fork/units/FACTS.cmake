add_library(dt_facts STATIC ${DT_SRC}/common/catalog_facts.cc)
target_link_libraries(dt_facts PUBLIC dt_versions dt_camera_facts)
dt_test(FACTS ${DT_TESTS}/FACTS/metadata.cc dt_facts)
