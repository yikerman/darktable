dt_test(PREVIEW_TOOLS_ZONES readings.cc dt_dispatch dt_operations)
dt_gtk_test(PREVIEW_TOOLS_ZONES_PANEL panel.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(PREVIEW_TOOLS_ZONES_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_PREVIEW_TOOLS_ZONES_PANEL>)
