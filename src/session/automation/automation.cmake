# One command layer serves every transport. It has no display and no main loop.
add_library(dt_values STATIC automation/value.cc)
target_link_libraries(dt_values PRIVATE PkgConfig::JSON_GLIB)

add_library(dt_commands STATIC automation/edit_values.cc automation/commands.cc
            automation/image_commands.cc)
target_link_libraries(dt_commands PUBLIC dt_batch dt_import dt_action dt_document dt_values PRIVATE dt_geography PkgConfig::GLIB)

add_library(dt_mcp STATIC automation/server.cc)
target_link_libraries(dt_mcp PUBLIC dt_commands PRIVATE PkgConfig::GLIB)

add_library(dt_dbus STATIC automation/dbus.cc)
target_link_libraries(dt_dbus PUBLIC dt_commands PRIVATE PkgConfig::GIO)
