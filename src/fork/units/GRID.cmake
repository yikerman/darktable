add_library(dt_grid STATIC ${DT_SRC}/develop/render/grid.cc)
target_link_libraries(dt_grid PUBLIC dt_buffer)
dt_test(GRID ${DT_TESTS}/GRID/maps.cc dt_grid)
