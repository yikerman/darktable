dt_test(OP_lut3d values.cc dt_operations dt_tiles dt_input_image dt_switch dt_style TIFF::TIFF PNG::PNG)
dt_device_tests(OP_lut3d)
dt_gtk_test(OP_lut3d_PANEL panel.cc dt_darkroom TIFF::TIFF)
target_compile_definitions(test_OP_lut3d PRIVATE
  DT_GMZ_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/multi.gmz" DT_EXPECT_GMIC=$<BOOL:${DT_GMIC}>)
if(TARGET test_OP_lut3d_PANEL)
  target_compile_definitions(test_OP_lut3d_PANEL PRIVATE
    DT_GMZ_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/multi.gmz")
endif()
