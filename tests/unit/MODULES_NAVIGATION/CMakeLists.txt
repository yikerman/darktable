if(BUILD_DESKTOP)
  dt_gtk_test(MODULES_NAVIGATION navigation.cc TIFF::TIFF)
  dt_desktop(test_MODULES_NAVIGATION)
endif()
