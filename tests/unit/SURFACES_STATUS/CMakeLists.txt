dt_gtk_test(SURFACES_STATUS caption.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(SURFACES_STATUS_2X env GDK_SCALE=2 $<TARGET_FILE:test_SURFACES_STATUS>)
dt_test(SURFACES_STATUS_GAMUT gamut.cc dt_cpu dt_operations dt_input_image)
