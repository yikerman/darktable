dt_test(OPERATION_READINGS readings.cc dt_dispatch dt_operations)
dt_gtk_test(OPERATION_READINGS_PANEL panel.cc dt_darkroom dt_import TIFF::TIFF)
dt_gtk_run(OPERATION_READINGS_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OPERATION_READINGS_PANEL>)
