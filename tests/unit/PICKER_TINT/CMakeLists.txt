dt_gtk_test(PICKER_TINT tint.cc dt_darkroom TIFF::TIFF)
dt_gtk_run(PICKER_TINT_2X env GDK_SCALE=2 $<TARGET_FILE:test_PICKER_TINT>)
