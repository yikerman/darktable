dt_test(OP_negadoctor values.cc dt_operations dt_codec)
dt_device_tests(OP_negadoctor)
dt_gtk_test(OP_negadoctor_PANEL panel.cc dt_panels dt_operations)
dt_gtk_run(OP_negadoctor_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_negadoctor_PANEL>)
