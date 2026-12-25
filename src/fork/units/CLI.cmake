add_executable(darktable-cli ${DT_SRC}/cli/main.cc)
target_link_libraries(darktable-cli PRIVATE dt_revision dt_file dt_commands dt_scripts PkgConfig::GLIB)

dt_test(CLI ${DT_TESTS}/CLI/reopen.cc dt_document dt_file TIFF::TIFF)
if(BUILD_TESTING)
  add_dependencies(test_CLI darktable-cli)
  target_compile_definitions(test_CLI PRIVATE DT_CLI_PATH="$<TARGET_FILE:darktable-cli>")
endif()
