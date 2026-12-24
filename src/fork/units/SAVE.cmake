add_library(dt_revision STATIC ${DT_SRC}/common/revision.cc)
target_link_libraries(dt_revision PUBLIC dt_versions dt_refs dt_codec)
find_package(Threads REQUIRED)
dt_test(SAVE ${DT_TESTS}/SAVE/revision.cc dt_revision Threads::Threads)
