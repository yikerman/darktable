if(BUILD_DESKTOP)
  dt_gtk_test(GTK_METADATA edit.cc TIFF::TIFF)
  dt_desktop(test_GTK_METADATA)
endif()
