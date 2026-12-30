dt_test(AUTOMATE commands.cc dt_commands TIFF::TIFF)
dt_test(AUTOMATE_DBUS dbus.cc dt_dbus dt_scripts TIFF::TIFF PkgConfig::GIO)
if(USE_LUA)
  dt_test(AUTOMATE_LUA lua.cc dt_lua TIFF::TIFF)
  add_dependencies(test_AUTOMATE_LUA darktable-cli)
  target_compile_definitions(test_AUTOMATE_LUA PRIVATE DT_CLI_PATH="$<TARGET_FILE:darktable-cli>"
    DT_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/batch.lua")
  dt_gtk_test(GTK_AUTOMATE widgets.cc dt_lua_desktop TIFF::TIFF)
endif()
