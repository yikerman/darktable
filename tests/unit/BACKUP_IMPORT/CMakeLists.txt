if(BUILD_DESKTOP)
  dt_gtk_test(BACKUP_IMPORT order.cc dt_backup TIFF::TIFF)
  dt_desktop(test_BACKUP_IMPORT)
endif()
