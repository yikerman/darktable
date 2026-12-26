if(BUILD_DESKTOP)
  dt_gtk_test(WORKSPACE workspace.cc TIFF::TIFF)
  dt_desktop(test_WORKSPACE)
endif()
