dt_test(OP_colorize values.cc dt_tiles dt_operations dt_codec)
dt_gtk_test(OP_colorize_PANEL panel.cc dt_panels dt_operations)
dt_gtk_run(OP_colorize_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_colorize_PANEL>)
dt_gtk_test(OP_colorize_PICK sample.cc dt_darkroom dt_import TIFF::TIFF)
