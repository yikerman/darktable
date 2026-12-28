dt_test(OP_ashift values.cc dt_tiles dt_operations dt_codec)
target_compile_definitions(test_OP_ashift PRIVATE DT_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}")
dt_device_tests(OP_ashift)
dt_gtk_test(OP_ashift_PANEL panel.cc dt_darkroom dt_import TIFF::TIFF)
