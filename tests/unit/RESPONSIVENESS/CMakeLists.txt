if(BUILD_DESKTOP)
  dt_gtk_test(RESPONSIVENESS navigation.cc TIFF::TIFF)
  dt_desktop(test_RESPONSIVENESS)
endif()
