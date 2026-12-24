add_library(dt_cache STATIC ${DT_SRC}/develop/render/cache.cc)
target_link_libraries(dt_cache PUBLIC dt_cpu dt_budget PRIVATE dt_hl_copy_window_cpu)
dt_test(CACHE ${DT_TESTS}/CACHE/reuse.cc dt_cache TIFF::TIFF)
