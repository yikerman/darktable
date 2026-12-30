dt_gtk_test(LEVELS_POINTS points.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(LEVELS_POINTS_2X env GDK_SCALE=2 $<TARGET_FILE:test_LEVELS_POINTS>)
