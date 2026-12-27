dt_test(OP_filmicrgb values.cc dt_tiles dt_operations dt_codec)
dt_device_tests(OP_filmicrgb)
dt_gtk_test(OP_filmicrgb_PANEL panel.cc dt_panels)
dt_gtk_run(OP_filmicrgb_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_filmicrgb_PANEL>)
