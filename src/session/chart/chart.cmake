add_library(dt_chart STATIC chart/calibration.cc chart/layout.cc chart/tool.cc)
target_link_libraries(dt_chart PUBLIC dt_point dt_grid dt_operation_settings PRIVATE dt_input_image PkgConfig::LCMS2
  PkgConfig::GLIB dt_hl_chart_sample_cpu dt_hl_chart_compare_cpu dt_hl_colorchecker_cpu
  dt_hl_lab_to_rgb_cpu dt_hl_rgb_to_lab_cpu)
