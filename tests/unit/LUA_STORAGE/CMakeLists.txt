if(USE_LUA)
  dt_test(LUA_STORAGE storage.cc dt_lua TIFF::TIFF PkgConfig::GLIB)
endif()
