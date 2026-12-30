if(BUILD_DESKTOP AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # exit status 77 skips a test where KWin is missing
  function(dt_nested_test name backend target)
    add_test(NAME ${name} COMMAND env GDK_BACKEND=${backend} sh "${CMAKE_CURRENT_SOURCE_DIR}/nest.sh" $<TARGET_FILE:${target}>)
    set_tests_properties(${name} PROPERTIES TIMEOUT 70 SKIP_RETURN_CODE 77)
  endfunction()

  if(TARGET PkgConfig::GTK_WAYLAND AND WAYLAND_SCANNER)
    add_executable(test_GTK_NATIVE_LAYER wayland.cc)
    target_link_libraries(test_GTK_NATIVE_LAYER PRIVATE dt_canvas dt_operations)
    target_link_options(test_GTK_NATIVE_LAYER PRIVATE "-Wl,--wrap=memfd_create"
      "-Wl,--wrap=dt_hl_resample_cpu" "-Wl,--wrap=dt_hl_frame_rgb_cpu" "-Wl,--wrap=dt_hl_layer_f16_cpu"
      "-Wl,--wrap=dt_hl_print_paper_cpu")
    dt_nested_test(GTK_NATIVE_LAYER wayland test_GTK_NATIVE_LAYER)
  endif()

  if(TARGET PkgConfig::GTK_X11)
    add_executable(test_GTK_NATIVE windows.cc)
    target_link_libraries(test_GTK_NATIVE PRIVATE TIFF::TIFF PkgConfig::LCMS2 PkgConfig::GTK_X11)
    dt_desktop(test_GTK_NATIVE)
    if(TARGET test_GTK_NATIVE_LAYER)
      dt_nested_test(GTK_NATIVE wayland test_GTK_NATIVE)
    endif()
    dt_nested_test(GTK_NATIVE_X11 x11 test_GTK_NATIVE)
  endif()
  dt_gtk_run(GTK_NATIVE_OPEN sh "${CMAKE_CURRENT_SOURCE_DIR}/open.sh" $<TARGET_FILE:darktable>
    "${PROJECT_SOURCE_DIR}/data/pixmaps/idbutton.png")
endif()
