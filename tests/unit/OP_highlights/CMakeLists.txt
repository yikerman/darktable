dt_test(OP_highlights values.cc dt_cpu dt_codec dt_operations TIFF::TIFF)
dt_device_tests(OP_highlights)
dt_gtk_test(OP_highlights_PANEL panel.cc dt_darkroom dt_import TIFF::TIFF)
dt_gtk_run(OP_highlights_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_highlights_PANEL>)
