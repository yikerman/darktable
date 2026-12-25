add_library(dt_browse STATIC ${DT_SRC}/common/browse.cc)
target_link_libraries(dt_browse PUBLIC dt_regions)
dt_test(BROWSE ${DT_TESTS}/BROWSE/collection.cc dt_browse)
