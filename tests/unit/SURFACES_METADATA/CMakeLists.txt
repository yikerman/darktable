if(BUILD_DESKTOP)
  dt_gtk_test(SURFACES_METADATA fields.cc TIFF::TIFF)
  dt_desktop(test_SURFACES_METADATA)
endif()
