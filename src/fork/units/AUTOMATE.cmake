find_package(PkgConfig REQUIRED)
pkg_check_modules(JSON_GLIB REQUIRED IMPORTED_TARGET json-glib-1.0)

# One command layer serves every transport. It has no display and no main loop.
add_library(dt_commands STATIC ${DT_SRC}/mcp/value.cc ${DT_SRC}/mcp/edit_values.cc ${DT_SRC}/mcp/commands.cc
            ${DT_SRC}/mcp/image_commands.cc)
target_link_libraries(dt_commands PUBLIC dt_batch dt_import dt_action dt_document PRIVATE dt_geography PkgConfig::JSON_GLIB)

add_library(dt_mcp STATIC ${DT_SRC}/mcp/server.cc)
target_link_libraries(dt_mcp PUBLIC dt_commands PRIVATE PkgConfig::GLIB)
add_executable(darktable-mcp ${DT_SRC}/mcp/main.cc)
target_link_libraries(darktable-mcp PRIVATE dt_mcp)

pkg_check_modules(DT_LUA QUIET IMPORTED_TARGET lua>=5.4)
# Headless executables link this name with or without an interpreter.
add_library(dt_scripts INTERFACE)
option(USE_LUA "Run Lua scripts with the system interpreter" ${DT_LUA_FOUND})
if(USE_LUA)
  if(NOT DT_LUA_FOUND)
    message(FATAL_ERROR "USE_LUA requires a system Lua >= 5.4")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DT_SRC}/lua/darktable.lua")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DT_SRC}/lua/desktop.lua")
  file(READ "${DT_SRC}/lua/darktable.lua" dt_prelude)
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/lua/lua_prelude.inc" CONTENT
"static constexpr char prelude[] = R\"prelude(@dt_prelude@)prelude\";
" @ONLY)
  file(READ "${DT_SRC}/lua/desktop.lua" dt_prelude)
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/lua/lua_desktop_prelude.inc" CONTENT
"static constexpr char desktop_prelude[] = R\"prelude(@dt_prelude@)prelude\";
" @ONLY)
  add_library(dt_lua STATIC ${DT_SRC}/lua/runtime.cc)
  target_include_directories(dt_lua PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/lua")
  target_link_libraries(dt_lua PUBLIC dt_commands PRIVATE PkgConfig::DT_LUA PkgConfig::GLIB)
  target_compile_definitions(dt_scripts INTERFACE DT_LUA)
  target_link_libraries(dt_scripts INTERFACE dt_lua)
  if(BUILD_DESKTOP)
    add_library(dt_lua_desktop STATIC ${DT_SRC}/lua/desktop.cc ${DT_SRC}/lua/widget/widgets.cc)
    target_include_directories(dt_lua_desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/lua")
    target_link_libraries(dt_lua_desktop PUBLIC dt_lua PkgConfig::GTK4
      PRIVATE dt_bauhaus dt_dialogs PkgConfig::DT_LUA)
  endif()
endif()

pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
add_library(dt_dbus STATIC ${DT_SRC}/common/dbus.cc)
target_link_libraries(dt_dbus PUBLIC dt_commands PRIVATE PkgConfig::GIO)

dt_test(AUTOMATE ${DT_TESTS}/AUTOMATE/commands.cc dt_commands TIFF::TIFF)
dt_test(AUTOMATE_MCP ${DT_TESTS}/AUTOMATE/mcp.cc dt_commands TIFF::TIFF)
if(BUILD_TESTING)
  add_dependencies(test_AUTOMATE_MCP darktable-mcp)
  target_compile_definitions(test_AUTOMATE_MCP PRIVATE DT_MCP_PATH="$<TARGET_FILE:darktable-mcp>")
endif()
if(BUILD_TESTING AND USE_LUA)
  dt_test(AUTOMATE_LUA ${DT_TESTS}/AUTOMATE/lua.cc dt_lua TIFF::TIFF)
  add_dependencies(test_AUTOMATE_LUA darktable-cli)
  target_compile_definitions(test_AUTOMATE_LUA PRIVATE DT_CLI_PATH="$<TARGET_FILE:darktable-cli>"
    DT_SCRIPT="${DT_TESTS}/AUTOMATE/batch.lua")
endif()
dt_test(AUTOMATE_DBUS ${DT_TESTS}/AUTOMATE/dbus.cc dt_dbus dt_scripts TIFF::TIFF PkgConfig::GIO)
if(BUILD_DESKTOP AND USE_LUA)
  dt_gtk_test(GTK_AUTOMATE ${DT_TESTS}/AUTOMATE/widgets.cc dt_lua_desktop TIFF::TIFF)
endif()
