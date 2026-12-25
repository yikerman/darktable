add_library(dt_batch STATIC ${DT_SRC}/common/catalog_handoff.cc ${DT_SRC}/control/jobs/export_batch.cc)
target_link_libraries(dt_batch PUBLIC dt_file dt_library PRIVATE PkgConfig::GLIB)
dt_test(BATCH ${DT_TESTS}/BATCH/outcomes.cc dt_batch TIFF::TIFF)
