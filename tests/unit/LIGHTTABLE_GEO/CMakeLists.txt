if(BUILD_DESKTOP)
  dt_gtk_test(LIGHTTABLE_GEO panel.cc TIFF::TIFF)
  dt_desktop(test_LIGHTTABLE_GEO)
endif()
