add_library(dt_import STATIC ${DT_SRC}/control/jobs/film_jobs.cc)
target_link_libraries(dt_import PUBLIC dt_library)
dt_test(GTK_FILES_QUEUE ${DT_TESTS}/GTK_FILES/queue.cc dt_import dt_batch TIFF::TIFF)
if(BUILD_DESKTOP)
  add_library(dt_files STATIC ${DT_SRC}/gui/import_metadata.cc ${DT_SRC}/gui/preferences.cc
    ${DT_SRC}/libs/import.cc ${DT_SRC}/libs/export.cc ${DT_SRC}/libs/export_metadata.cc)
  target_link_libraries(dt_files PUBLIC dt_import dt_batch dt_dialogs dt_transfer dt_theme dt_input)
  dt_gtk_test(GTK_FILES ${DT_TESTS}/GTK_FILES/files.cc dt_lighttable TIFF::TIFF)
endif()
