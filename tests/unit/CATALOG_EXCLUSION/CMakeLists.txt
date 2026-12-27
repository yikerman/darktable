dt_test(CATALOG_EXCLUSION exclusion.cc dt_retention)
target_compile_definitions(test_CATALOG_EXCLUSION PRIVATE DT_FIXTURES="${PROJECT_SOURCE_DIR}/tests/unit/UPGRADE")
