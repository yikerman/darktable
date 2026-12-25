dt_test(STRICT catalog.cc dt_revision dt_retention dt_backup dt_operation_specs)
add_dependencies(test_STRICT darktable-cli darktable-mcp)
target_compile_definitions(test_STRICT PRIVATE DT_FIXTURES="${PROJECT_SOURCE_DIR}/tests/unit/UPGRADE"
  DT_CLI_PATH="$<TARGET_FILE:darktable-cli>" DT_MCP_PATH="$<TARGET_FILE:darktable-mcp>")
dt_gtk_test(STRICT_PANELS panels.cc dt_panels dt_input_image)
