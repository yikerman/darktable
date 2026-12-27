dt_test(OP_colorharmonizer values.cc dt_operations dt_codec)
dt_device_tests(OP_colorharmonizer)
dt_gtk_test(OP_colorharmonizer_PANEL panel.cc dt_panels)
dt_gtk_run(OP_colorharmonizer_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_colorharmonizer_PANEL>)
