dt_gtk_test(LEVELS_REGION region.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(LEVELS_REGION_2X env GDK_SCALE=2 $<TARGET_FILE:test_LEVELS_REGION>)
