dt_operation(ashift PANEL QUICK PANEL_LIBRARIES dt_guides KERNELS projective bilateral_grid ashift_gamma SOURCES fit.cc LIBRARIES dt_camera_facts dt_hl_ashift_features_cpu dt_point)
target_link_libraries(dt_operation_settings PRIVATE PkgConfig::LCMS2)
target_sources(dt_operation_code PRIVATE structure.cc)
