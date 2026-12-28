dt_gtk_test(MODULES_DEFAULTS defaults.cc dt_panels dt_analysis TIFF::TIFF PkgConfig::LCMS2)
dt_gtk_run(MODULES_DEFAULTS_2X env GDK_SCALE=2 $<TARGET_FILE:test_MODULES_DEFAULTS>)
