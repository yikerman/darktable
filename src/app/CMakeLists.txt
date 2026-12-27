add_executable(darktable-cli cli_main.cc)
target_link_libraries(darktable-cli PRIVATE dt_revision dt_file dt_commands dt_scripts PkgConfig::GLIB)

add_executable(darktable-mcp mcp_main.cc)
target_link_libraries(darktable-mcp PRIVATE dt_mcp)

add_executable(darktable-chart chart_main.cc)
target_link_libraries(darktable-chart PRIVATE dt_chart dt_operations PkgConfig::GLIB)

if(BUILD_DESKTOP)
  target_compile_definitions(darktable-chart PRIVATE DT_CHART_DESKTOP)
  target_link_libraries(darktable-chart PRIVATE dt_chart_view)

  add_executable(darktable desktop_main.cc)
  set_source_files_properties(desktop_main.cc PROPERTIES COMPILE_DEFINITIONS DT_VERSION=\"${DT_VERSION}\")
  target_link_libraries(darktable PRIVATE dt_theme)
  dt_desktop(darktable)
endif()
