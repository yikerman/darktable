dt_gtk_test(MASK_FRAME frame.cc dt_darkroom)
dt_gtk_run(MASK_FRAME_2X env GDK_SCALE=2 $<TARGET_FILE:test_MASK_FRAME>)
