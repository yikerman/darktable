dt_test(RECIPES recipes.cc dt_library dt_document dt_action dt_operation_specs)
target_compile_definitions(test_RECIPES PRIVATE DT_FIXTURES="${PROJECT_SOURCE_DIR}/tests/unit/UPGRADE")
dt_test(RECIPES_TEAL teal.cc dt_style dt_operations dt_cpu)
dt_test(RECIPES_LUT lut.cc dt_import dt_file dt_document TIFF::TIFF)
