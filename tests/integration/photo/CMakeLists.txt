dt_test(RAW raw.cc dt_cpu dt_document dt_file TIFF::TIFF)
add_dependencies(test_RAW darktable-cli)
target_compile_definitions(test_RAW PRIVATE DT_CLI_PATH="$<TARGET_FILE:darktable-cli>")
