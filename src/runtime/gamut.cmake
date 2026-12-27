add_library(dt_gamut STATIC gamut.cc)
target_link_libraries(dt_gamut PUBLIC dt_point PkgConfig::LCMS2 PRIVATE dt_hl_jz_gamut_cpu dt_hl_ucs_gamut_cpu)
