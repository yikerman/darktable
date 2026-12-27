dt_test(OP_denoiseprofile_DNG dng.cc dt_input_image PkgConfig::EXIV2)
dt_test(OP_denoiseprofile values.cc dt_cache dt_operations dt_codec)
dt_device_tests(OP_denoiseprofile)
dt_gtk_test(OP_denoiseprofile_PANEL panel.cc dt_panels)
