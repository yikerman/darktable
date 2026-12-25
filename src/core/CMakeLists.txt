add_library(dt_buffer STATIC buffer.cc)
target_link_libraries(dt_buffer PUBLIC Halide::Runtime)

add_library(dt_geo STATIC geo.cc)
target_link_libraries(dt_geo PRIVATE PkgConfig::GLIB)

add_library(dt_grid STATIC grid.cc)
target_link_libraries(dt_grid PUBLIC dt_buffer)

add_library(dt_queue STATIC work_queue.cc)
target_link_libraries(dt_queue PUBLIC Threads::Threads)

add_library(dt_source STATIC source.cc)
target_link_libraries(dt_source PRIVATE PkgConfig::GLIB)

add_library(dt_target STATIC bound_target.cc)
target_link_libraries(dt_target PUBLIC dt_source PRIVATE PkgConfig::LCMS2)

dt_fragments()
