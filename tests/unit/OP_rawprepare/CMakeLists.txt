dt_test(OP_rawprepare levels.cc dt_tiles dt_input_image dt_codec dt_operations dt_style TIFF::TIFF)
target_compile_definitions(test_OP_rawprepare PRIVATE DT_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}")
dt_device_tests(OP_rawprepare)
dt_gtk_test(OP_rawprepare_PANEL panel.cc dt_darkroom dt_import TIFF::TIFF)
