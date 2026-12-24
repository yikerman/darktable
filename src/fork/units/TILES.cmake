add_library(dt_tiles STATIC ${DT_SRC}/develop/render/tiles.cc)
target_link_libraries(dt_tiles PUBLIC dt_cpu dt_budget PRIVATE dt_hl_copy_window_cpu)
dt_test(TILES ${DT_TESTS}/TILES/windows.cc dt_tiles TIFF::TIFF)
