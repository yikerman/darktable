add_library(dt_library STATIC ${DT_SRC}/common/library.cc)
target_link_libraries(dt_library PUBLIC dt_style dt_photo_groups dt_file_ops dt_cpu dt_queue PRIVATE dt_geography)
dt_test(LIBRARY ${DT_TESTS}/LIBRARY/import.cc dt_library TIFF::TIFF)
