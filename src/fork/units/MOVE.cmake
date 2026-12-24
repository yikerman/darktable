add_library(dt_file_ops STATIC ${DT_SRC}/common/file_ops.cc)
target_link_libraries(dt_file_ops PUBLIC dt_versions PRIVATE dt_queue)
dt_test(MOVE ${DT_TESTS}/MOVE/restart.cc dt_file_ops dt_queue dt_revision)
