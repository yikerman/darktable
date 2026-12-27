dt_test(OP_colorbalancergb values.cc dt_operations dt_codec)
dt_device_tests(OP_colorbalancergb)
dt_gtk_test(OP_colorbalancergb_PANEL panel.cc dt_panels)
dt_gtk_run(OP_colorbalancergb_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_colorbalancergb_PANEL>)
