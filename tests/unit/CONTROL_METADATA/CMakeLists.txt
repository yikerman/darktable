dt_gtk_test(CONTROL_METADATA controls.cc dt_panels)
dt_gtk_run(CONTROL_METADATA_2X env GDK_SCALE=2 $<TARGET_FILE:test_CONTROL_METADATA>)
