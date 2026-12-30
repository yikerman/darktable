dt_test(FRAME_PROJECTION geometry.cc dt_dispatch dt_operations dt_views)
dt_gtk_test(FRAME_PROJECTION_PANEL panel.cc dt_darkroom)
dt_gtk_run(FRAME_PROJECTION_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_FRAME_PROJECTION_PANEL>)
