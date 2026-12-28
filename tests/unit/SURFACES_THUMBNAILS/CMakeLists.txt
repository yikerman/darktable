if(BUILD_DESKTOP)
  dt_gtk_test(SURFACES_THUMBNAILS labels.cc dt_thumbtable dt_import TIFF::TIFF)
endif()
