pkg_check_modules(LENSFUN REQUIRED IMPORTED_TARGET lensfun>=0.3.4)
target_link_libraries(dt_operation_settings PRIVATE PkgConfig::LENSFUN)
dt_operation(lens PANEL PANEL_LIBRARIES dt_guides SOURCES calibration.cc metadata.cc
  KERNELS lens_manual lensfun_vignette lensfun_warp lens_metadata_vignette lens_metadata_warp)
