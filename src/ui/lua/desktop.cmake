if(USE_LUA)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/lua/desktop.lua")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/lua/desktop.lua" dt_prelude)
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/lua/lua_desktop_prelude.inc" CONTENT
"static constexpr char desktop_prelude[] = R\"prelude(@dt_prelude@)prelude\";
" @ONLY)
  add_library(dt_lua_desktop STATIC lua/desktop.cc lua/widget/widgets.cc)
  target_include_directories(dt_lua_desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/lua")
  target_link_libraries(dt_lua_desktop PUBLIC dt_lua PkgConfig::GTK4
    PRIVATE dt_bauhaus dt_dialogs PkgConfig::DT_LUA)
endif()
