add_library(dt_spatial STATIC ${DT_SRC}/develop/render/spatial.cc)
target_link_libraries(dt_spatial PUBLIC dt_grid dt_cover PRIVATE dt_hl_reorient_cpu dt_hl_resample_cpu)
dt_test(SPATIAL ${DT_TESTS}/SPATIAL/transport.cc dt_spatial dt_prepare)
