dt_test(OP_demosaic reconstruct.cc dt_demosaic dt_tiles dt_input_image dt_codec dt_operations TIFF::TIFF)
dt_device_tests(OP_demosaic)
dt_gtk_test(OP_demosaic_PANEL panel.cc dt_darkroom dt_import TIFF::TIFF)
