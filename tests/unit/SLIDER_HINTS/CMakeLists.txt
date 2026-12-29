dt_gtk_test(SLIDER_HINTS tooltip.cc dt_bauhaus)
dt_gtk_run(SLIDER_HINTS_2X env GDK_SCALE=2 $<TARGET_FILE:test_SLIDER_HINTS>)
