dt_test(BRUSH_FALLOFF coverage.cc dt_document dt_style dt_tiles dt_operations)
target_compile_definitions(test_BRUSH_FALLOFF PRIVATE DT_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}")
dt_device_tests(BRUSH_FALLOFF)
