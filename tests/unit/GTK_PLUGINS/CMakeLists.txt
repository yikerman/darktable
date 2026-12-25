set(stale_dir "${CMAKE_CURRENT_BINARY_DIR}/stale/lib/darktable/plugins")
add_library(test_stale_module MODULE stale.c)
set_target_properties(test_stale_module PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${stale_dir}" OUTPUT_NAME velvia)
dt_test(GTK_PLUGINS backend.cc dt_ai dt_operations)
add_dependencies(test_GTK_PLUGINS test_stale_module)
target_compile_definitions(test_GTK_PLUGINS PRIVATE DT_TEST_AI=$<BOOL:${USE_AI}>
  DT_MODEL_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/models")
set_tests_properties(GTK_PLUGINS PROPERTIES WORKING_DIRECTORY "${stale_dir}"
  ENVIRONMENT "LD_LIBRARY_PATH=${stale_dir}")

dt_test(GTK_PLUGINS_CHART chart.cc dt_chart PkgConfig::LCMS2)
dt_gtk_test(GTK_PLUGINS_EDITOR editor.cc dt_chart_view dt_operations)
dt_gtk_run(GTK_PLUGINS_EDITOR_2X env GDK_SCALE=2 $<TARGET_FILE:test_GTK_PLUGINS_EDITOR>)
