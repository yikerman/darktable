add_library(dt_spektra STATIC model.cc pack.cc download.cc)
target_link_libraries(dt_spektra PRIVATE dt_source dt_point PkgConfig::JSON_GLIB CURL::libcurl)
dt_operation(spektrafilm PANEL ACTIONS QUICK KERNELS
  spektra_expose spektra_inhibitor spektra_develop
  spektra_spectral spektra_print spektra_convolve
  spektra_recursive spektra_reduce spektra_expand
  spektra_mix spektra_position spektra_particle
  spektra_grain spektra_recover spektra_glare
  spektra_scan spektra_compress spektra_finish spektra_lightness
  PANEL_LIBRARIES dt_spektra
  LIBRARIES dt_spektra dt_point)
