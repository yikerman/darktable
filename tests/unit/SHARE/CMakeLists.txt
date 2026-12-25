dt_test(SHARE destinations.cc dt_share TIFF::TIFF PkgConfig::GLIB)
dt_test(SHARE_TRANSPORT transport.cc dt_share TIFF::TIFF PkgConfig::EXIV2)
dt_gtk_test(SHARE_PANEL panel.cc dt_share_panel TIFF::TIFF)
dt_gtk_run(SHARE_PANEL_2X env GDK_SCALE=2 $<TARGET_FILE:test_SHARE_PANEL>)
