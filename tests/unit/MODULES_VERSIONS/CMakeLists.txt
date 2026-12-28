if(BUILD_DESKTOP)
  dt_gtk_test(MODULES_VERSIONS versions.cc TIFF::TIFF)
  dt_desktop(test_MODULES_VERSIONS)
endif()
