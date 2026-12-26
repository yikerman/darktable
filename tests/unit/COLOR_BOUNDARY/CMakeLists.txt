dt_test(COLOR_BOUNDARY commands.cc dt_library dt_switch dt_originals dt_cpu dt_operations dt_input_image TIFF::TIFF)
dt_gtk_test(COLOR_BOUNDARY_DARKROOM darkroom.cc dt_darkroom TIFF::TIFF)
# the profiles of a sensor, on a device as well
dt_test(COLOR_BOUNDARY_PROFILES profiles.cc dt_cpu dt_camera_profile dt_operations dt_input_image TIFF::TIFF PkgConfig::LCMS2)
dt_device_tests(COLOR_BOUNDARY_PROFILES)
dt_test(COLOR_BOUNDARY_OUTPUT output.cc dt_library dt_switch dt_print dt_file dt_operations dt_input_image
  TIFF::TIFF PkgConfig::LCMS2)
dt_gtk_test(COLOR_BOUNDARY_PANELS panels.cc dt_panels dt_input_image TIFF::TIFF PkgConfig::LCMS2)
