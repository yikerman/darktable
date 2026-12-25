if(BUILD_DESKTOP)
  dt_gtk_test(NAV workspace.cc dt_theme TIFF::TIFF)
  dt_desktop(test_NAV)
endif()
