dt_gtk_test(PICKER_FRAME frame.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(PICKER_FRAME_2X env GDK_SCALE=2 $<TARGET_FILE:test_PICKER_FRAME>)
