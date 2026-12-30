target_link_libraries(dt_tethering PRIVATE dt_settings)
dt_part(handoff SOURCES libs/camera.cc LIBRARIES dt_print_view dt_share_panel dt_tethering)
