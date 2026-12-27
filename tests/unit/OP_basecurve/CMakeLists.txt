dt_test(OP_basecurve values.cc dt_operations dt_codec)
dt_device_tests(OP_basecurve)
dt_gtk_test(OP_basecurve_PANEL panel.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(OP_basecurve_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_basecurve_PANEL>)
