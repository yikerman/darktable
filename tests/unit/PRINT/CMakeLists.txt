dt_test(PRINT page.cc dt_print dt_import TIFF::TIFF PkgConfig::LCMS2)
dt_gtk_test(PRINT_VIEW view.cc dt_print_view dt_import TIFF::TIFF PkgConfig::LCMS2)
dt_gtk_run(PRINT_VIEW_2X env GDK_SCALE=2 $<TARGET_FILE:test_PRINT_VIEW>)
