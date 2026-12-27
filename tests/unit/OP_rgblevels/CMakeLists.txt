dt_test(OP_rgblevels levels.cc dt_codec dt_tiles dt_operations dt_action)
dt_device_tests(OP_rgblevels)
dt_gtk_test(OP_rgblevels_PANEL panel.cc dt_panels dt_analysis dt_import)
dt_gtk_run(OP_rgblevels_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_rgblevels_PANEL>)
