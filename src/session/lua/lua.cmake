pkg_check_modules(DT_LUA QUIET IMPORTED_TARGET GLOBAL lua>=5.4)
# Headless executables link this name with or without an interpreter.
add_library(dt_scripts INTERFACE)
option(USE_LUA "Run Lua scripts with the system interpreter" ${DT_LUA_FOUND})
if(USE_LUA)
  if(NOT DT_LUA_FOUND)
    message(FATAL_ERROR "USE_LUA requires a system Lua >= 5.4")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/lua/darktable.lua")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/lua/darktable.lua" dt_prelude)
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/lua/lua_prelude.inc" CONTENT
"static constexpr char prelude[] = R\"prelude(@dt_prelude@)prelude\";
" @ONLY)
  add_library(dt_lua STATIC lua/runtime.cc)
  target_include_directories(dt_lua PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/lua")
  target_link_libraries(dt_lua PUBLIC dt_commands PRIVATE PkgConfig::DT_LUA PkgConfig::GLIB)
  target_compile_definitions(dt_scripts INTERFACE DT_LUA)
  target_link_libraries(dt_scripts INTERFACE dt_lua)
endif()
