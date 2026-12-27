dt_test(OP_exposure exposure.cc dt_codec dt_cpu dt_input_image dt_operations TIFF::TIFF)
target_compile_definitions(test_OP_exposure PRIVATE DT_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}")
dt_gtk_test(OP_exposure_PANEL panel.cc dt_panels dt_analysis dt_import TIFF::TIFF)
dt_gtk_run(OP_exposure_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_OP_exposure_PANEL>)
