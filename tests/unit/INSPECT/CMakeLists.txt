dt_gtk_test(INSPECT picker.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(INSPECT_2X env GDK_SCALE=2 $<TARGET_FILE:test_INSPECT>)
