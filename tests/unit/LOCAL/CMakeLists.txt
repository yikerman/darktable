dt_test(LOCAL contract.cc dt_cpu dt_tiles dt_operations dt_codec)
dt_device_kernels(test_LOCAL blurs_convolve histogram_rgb)
dt_device_tests(LOCAL)
dt_gtk_test(LOCAL_PANEL panel.cc dt_darkroom dt_import TIFF::TIFF)
