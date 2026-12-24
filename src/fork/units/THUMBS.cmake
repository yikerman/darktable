add_library(dt_thumbnails STATIC ${DT_SRC}/develop/render/thumbnail.cc)
target_link_libraries(dt_thumbnails PUBLIC dt_cpu dt_browse dt_dispatch dt_revision dt_queue)
dt_test(THUMBS ${DT_TESTS}/THUMBS/binding.cc dt_thumbnails dt_library TIFF::TIFF)
