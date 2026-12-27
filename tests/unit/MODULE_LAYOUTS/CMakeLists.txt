dt_gtk_test(MODULE_LAYOUTS layouts.cc dt_desk)
dt_gtk_run(MODULE_LAYOUTS_2X env GDK_SCALE=2 $<TARGET_FILE:test_MODULE_LAYOUTS>)
