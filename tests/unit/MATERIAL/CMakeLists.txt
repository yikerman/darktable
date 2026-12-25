dt_test(MATERIAL assets.cc dt_material dt_revision dt_tiles dt_input_image dt_operations TIFF::TIFF)
target_compile_definitions(test_MATERIAL PRIVATE
  DT_MODEL_FIXTURE="${PROJECT_SOURCE_DIR}/tests/unit/GTK_PLUGINS/models/test-multiply")
