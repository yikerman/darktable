if(BUILD_DESKTOP)
  # exit status 77 skips a test where KWin is missing
  function(dt_nested_test name backend target)
    add_test(NAME ${name} COMMAND env GDK_BACKEND=${backend} sh "${CMAKE_CURRENT_SOURCE_DIR}/nest.sh" $<TARGET_FILE:${target}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 70 SKIP_RETURN_CODE 77)
  endfunction()

  add_executable(test_GTK_NATIVE_LAYER wayland.cc)
  target_link_libraries(test_GTK_NATIVE_LAYER PRIVATE dt_canvas dt_operations)
  dt_nested_test(GTK_NATIVE_LAYER wayland test_GTK_NATIVE_LAYER)

  add_executable(test_GTK_NATIVE windows.cc)
  target_link_libraries(test_GTK_NATIVE PRIVATE TIFF::TIFF PkgConfig::LCMS2 PkgConfig::GTK4_NATIVE)
  dt_desktop(test_GTK_NATIVE)
  dt_nested_test(GTK_NATIVE wayland test_GTK_NATIVE)
  dt_nested_test(GTK_NATIVE_X11 x11 test_GTK_NATIVE)
  dt_gtk_run(GTK_NATIVE_OPEN sh "${CMAKE_CURRENT_SOURCE_DIR}/open.sh" $<TARGET_FILE:darktable>
    "${PROJECT_SOURCE_DIR}/data/pixmaps/idbutton.png")
endif()
