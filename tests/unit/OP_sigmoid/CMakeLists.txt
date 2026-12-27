dt_test(OP_sigmoid values.cc dt_operations dt_codec dt_cpu TIFF::TIFF)
target_compile_definitions(test_OP_sigmoid PRIVATE DT_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}")
dt_device_tests(OP_sigmoid)
dt_gtk_test(OP_sigmoid_PANEL panel.cc dt_darkroom TIFF::TIFF)
