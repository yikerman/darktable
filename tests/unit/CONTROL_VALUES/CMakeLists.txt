dt_test(CONTROL_VALUES_AUTOMATION automation.cc dt_commands)
dt_gtk_test(CONTROL_VALUES native.cc dt_darkroom)
dt_gtk_run(CONTROL_VALUES_2X env GDK_SCALE=2 $<TARGET_FILE:test_CONTROL_VALUES>)
