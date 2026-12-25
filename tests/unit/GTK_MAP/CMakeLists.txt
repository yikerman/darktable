dt_test(GTK_MAP_DATA locations.cc dt_geography dt_import TIFF::TIFF PkgConfig::EXIV2)
dt_gtk_test(GTK_MAP map.cc dt_map dt_import TIFF::TIFF)
dt_gtk_run(GTK_MAP_2X env GDK_SCALE=2 $<TARGET_FILE:test_GTK_MAP>)
