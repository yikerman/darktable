# 4.22 has gtk_snapshot_push_composite()
pkg_check_modules(GTK4_NATIVE REQUIRED IMPORTED_TARGET GLOBAL gtk4-wayland>=4.22 gtk4-x11>=4.22 wayland-client xrandr)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
add_library(dt_native STATIC gui/display.cc gui/presenter_wayland.cc)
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
