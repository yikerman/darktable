dt_test(MASK_TOOLS ranges.cc dt_codec dt_tiles dt_operations dt_action)
dt_gtk_test(MASK_TOOLS_PANEL panel.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(MASK_TOOLS_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_MASK_TOOLS_PANEL>)
