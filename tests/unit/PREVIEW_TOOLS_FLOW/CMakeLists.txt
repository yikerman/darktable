dt_test(PREVIEW_TOOLS_FLOW input.cc dt_dispatch dt_operations)
dt_device_tests(PREVIEW_TOOLS_FLOW)
dt_gtk_test(PREVIEW_TOOLS_FLOW_PANEL panel.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(PREVIEW_TOOLS_FLOW_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_PREVIEW_TOOLS_FLOW_PANEL>)
