dt_test(OP_colorzones values.cc dt_operations dt_codec)
dt_device_tests(OP_colorzones)
dt_gtk_test(OP_colorzones_PANEL panel.cc dt_panels)
dt_gtk_run(OP_colorzones_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_colorzones_PANEL>)
