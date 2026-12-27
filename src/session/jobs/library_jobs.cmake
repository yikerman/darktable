add_library(dt_library_jobs STATIC jobs/library_jobs.cc)
target_link_libraries(dt_library_jobs PUBLIC dt_library dt_action PRIVATE dt_import dt_input_image PkgConfig::GIO)
