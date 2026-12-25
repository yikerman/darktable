dt_test(CLI reopen.cc dt_document dt_file TIFF::TIFF)
add_dependencies(test_CLI darktable-cli)
target_compile_definitions(test_CLI PRIVATE DT_CLI_PATH="$<TARGET_FILE:darktable-cli>")
