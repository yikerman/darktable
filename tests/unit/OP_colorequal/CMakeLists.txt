dt_test(OP_colorequal values.cc dt_operations dt_codec)
dt_device_tests(OP_colorequal)
dt_gtk_test(OP_colorequal_PANEL panel.cc dt_panels)
dt_gtk_run(OP_colorequal_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_colorequal_PANEL>)
