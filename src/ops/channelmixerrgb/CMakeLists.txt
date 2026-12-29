dt_operation(channelmixerrgb PANEL ACTIONS SOURCES light.cc KERNELS channelmixerrgb checker_patches
  LIBRARIES dt_camera_profile PkgConfig::LCMS2 PANEL_LIBRARIES dt_camera_profile PkgConfig::LCMS2)
target_sources(dt_operation_code PRIVATE checker.cc)

if(BUILD_DESKTOP)
  set(white_balance "${PROJECT_SOURCE_DIR}/data/wb_presets.json")
  configure_file("${white_balance}" "${PROJECT_BINARY_DIR}/share/darktable/wb_presets.json" COPYONLY)
  install(FILES "${white_balance}" DESTINATION share/darktable COMPONENT camera_presets)
  target_sources(dt_operation_code PRIVATE presets.cc)
  target_link_libraries(dt_operation_code PRIVATE PkgConfig::JSON_GLIB)
endif()
