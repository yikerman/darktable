dt_test(OP_blurs values.cc dt_operations dt_codec dt_style)
target_compile_definitions(test_OP_blurs PRIVATE DT_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}")
dt_device_tests(OP_blurs)
dt_gtk_test(OP_blurs_PANEL panel.cc dt_panels)
