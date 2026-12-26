if(BUILD_DESKTOP)
  dt_gtk_test(FILMSTRIP_SELECTION selection.cc TIFF::TIFF)
  dt_desktop(test_FILMSTRIP_SELECTION)
endif()
