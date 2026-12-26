dt_test(OP_scalepixels values.cc dt_tiles dt_operations dt_codec JPEG::JPEG TIFF::TIFF)
dt_device_tests(OP_scalepixels)
dt_gtk_test(OP_scalepixels_PANEL panel.cc dt_darkroom TIFF::TIFF)
