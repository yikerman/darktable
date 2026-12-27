if(BUILD_DESKTOP)
  dt_gtk_test(UTILITY_PRESETS presets.cc TIFF::TIFF)
  dt_desktop(test_UTILITY_PRESETS)
endif()
