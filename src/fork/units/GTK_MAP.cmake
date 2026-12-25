find_package(LibXml2 2.6 REQUIRED)

add_library(dt_regions STATIC ${DT_SRC}/common/map_regions.cc ${DT_SRC}/libs/map_locations.cc)
target_link_libraries(dt_regions PUBLIC dt_facts)

add_library(dt_geography STATIC ${DT_SRC}/libs/geotagging.cc ${DT_SRC}/libs/location.cc ${DT_SRC}/libs/map_settings.cc)
target_link_libraries(dt_geography PUBLIC dt_browse PRIVATE PkgConfig::EXIV2 PkgConfig::GLIB LibXml2::LibXml2)
dt_test(GTK_MAP_DATA ${DT_TESTS}/GTK_MAP/locations.cc dt_geography dt_library TIFF::TIFF PkgConfig::EXIV2)

if(BUILD_DESKTOP)
  find_package(CURL 7.56 REQUIRED)
  add_library(dt_map STATIC ${DT_SRC}/views/map.cc ${DT_SRC}/libs/map_tiles.cc)
  target_link_libraries(dt_map PUBLIC dt_geography dt_input dt_paint dt_transfer dt_dialogs dt_thumbtable dt_files
    PRIVATE CURL::libcurl)
  dt_gtk_test(GTK_MAP ${DT_TESTS}/GTK_MAP/map.cc dt_map dt_library TIFF::TIFF)
  if(BUILD_TESTING)
    dt_gtk_run(GTK_MAP_2X env GDK_SCALE=2 $<TARGET_FILE:test_GTK_MAP>)
  endif()
endif()
