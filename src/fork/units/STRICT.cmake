if(BUILD_TESTING)
  dt_test(STRICT ${DT_TESTS}/STRICT/catalog.cc dt_revision dt_retention dt_backup dt_fields)
  add_dependencies(test_STRICT darktable-cli darktable-mcp)
  target_compile_definitions(test_STRICT PRIVATE DT_FIXTURES="${DT_TESTS}/UPGRADE"
    DT_CLI_PATH="$<TARGET_FILE:darktable-cli>" DT_MCP_PATH="$<TARGET_FILE:darktable-mcp>")
  if(BUILD_DESKTOP)
    dt_gtk_test(STRICT_PANELS ${DT_TESTS}/STRICT/panels.cc dt_panels dt_input_image)
  endif()
endif()
