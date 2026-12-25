dt_test(OP_colorchecker values.cc dt_tiles dt_operations dt_codec)
dt_device_tests(OP_colorchecker)
dt_gtk_test(OP_colorchecker_PANEL panel.cc dt_panels dt_chart)
dt_gtk_run(OP_colorchecker_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_colorchecker_PANEL>)
