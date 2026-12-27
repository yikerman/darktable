if(BUILD_DESKTOP)
  dt_gtk_test(LABEL_CONTROLS controls.cc TIFF::TIFF)
  dt_desktop(test_LABEL_CONTROLS)
endif()
