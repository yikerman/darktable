dt_test(OP_profile_gamma values.cc dt_tiles dt_operations dt_codec dt_cache dt_input_image JPEG::JPEG TIFF::TIFF)
dt_device_tests(OP_profile_gamma)
dt_gtk_test(OP_profile_gamma_PANEL panel.cc dt_panels dt_analysis TIFF::TIFF)
dt_gtk_run(OP_profile_gamma_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_profile_gamma_PANEL>)
