dt_test(OP_rgbcurve values.cc dt_operations dt_codec)
dt_device_tests(OP_rgbcurve)
dt_gtk_test(OP_rgbcurve_PANEL panel.cc dt_panels dt_chart)
dt_gtk_run(OP_rgbcurve_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_rgbcurve_PANEL>)
