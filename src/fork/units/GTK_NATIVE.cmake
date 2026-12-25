if(BUILD_DESKTOP)
  # 4.22 has gtk_snapshot_push_composite()
  pkg_check_modules(GTK4_NATIVE REQUIRED IMPORTED_TARGET gtk4-wayland>=4.22 gtk4-x11>=4.22 wayland-client xrandr)
  find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
  add_library(dt_native STATIC ${DT_SRC}/gui/display.cc ${DT_SRC}/gui/presenter_wayland.cc)
  foreach(protocol IN ITEMS color-management-v1 viewporter)
    set(xml "${DT_SRC}/external/wayland-protocols/${protocol}.xml")
    set(out "${CMAKE_CURRENT_BINARY_DIR}/wayland/${protocol}")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/wayland")
    add_custom_command(OUTPUT "${out}-client-protocol.h" "${out}-protocol.c"
      COMMAND "${WAYLAND_SCANNER}" client-header "${xml}" "${out}-client-protocol.h"
      COMMAND "${WAYLAND_SCANNER}" private-code "${xml}" "${out}-protocol.c"
      DEPENDS "${xml}" VERBATIM)
    target_sources(dt_native PRIVATE "${out}-client-protocol.h" "${out}-protocol.c")
  endforeach()
  target_include_directories(dt_native PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/wayland")
  target_link_libraries(dt_native PUBLIC dt_frame PkgConfig::GTK4 PRIVATE PkgConfig::GTK4_NATIVE
    dt_hl_frame_rgb_cpu dt_hl_layer_f16_cpu dt_hl_resample_cpu)

  if(BUILD_TESTING)
    # exit status 77 skips a test where KWin is missing
    function(dt_nested_test name backend target)
      add_test(NAME ${name} COMMAND env GDK_BACKEND=${backend} sh "${DT_TESTS}/GTK_NATIVE/nest.sh" $<TARGET_FILE:${target}>)
      set_tests_properties(${name} PROPERTIES TIMEOUT 70 SKIP_RETURN_CODE 77)
    endfunction()

    add_executable(test_GTK_NATIVE_LAYER ${DT_TESTS}/GTK_NATIVE/wayland.cc)
    target_link_libraries(test_GTK_NATIVE_LAYER PRIVATE dt_canvas)
    dt_nested_test(GTK_NATIVE_LAYER wayland test_GTK_NATIVE_LAYER)

    add_executable(test_GTK_NATIVE ${DT_TESTS}/GTK_NATIVE/windows.cc)
    target_link_libraries(test_GTK_NATIVE PRIVATE TIFF::TIFF PkgConfig::LCMS2 PkgConfig::GTK4_NATIVE)
    dt_desktop(test_GTK_NATIVE)
    dt_nested_test(GTK_NATIVE wayland test_GTK_NATIVE)
    dt_nested_test(GTK_NATIVE_X11 x11 test_GTK_NATIVE)
    dt_gtk_run(GTK_NATIVE_OPEN sh ${DT_TESTS}/GTK_NATIVE/open.sh $<TARGET_FILE:darktable>
      ${DT_SRC}/../data/pixmaps/idbutton.png)
  endif()
endif()
