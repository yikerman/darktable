dt_test(OP_rasterfile values.cc dt_operations dt_cover dt_input_image dt_switch dt_style TIFF::TIFF PNG::PNG)
dt_device_tests(OP_rasterfile)
dt_gtk_test(OP_rasterfile_PANEL panel.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(OP_rasterfile_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_rasterfile_PANEL>)
