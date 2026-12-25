dt_test(MASKS coverage.cc dt_action dt_file dt_codec dt_material TIFF::TIFF)
dt_device_tests(MASKS)
dt_gtk_test(MASKS_STROKE stroke.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(MASKS_STROKE_2X env GDK_SCALE=2 $<TARGET_FILE:test_MASKS_STROKE>)
