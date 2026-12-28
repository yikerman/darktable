if(BUILD_DESKTOP)
  dt_gtk_test(MODULES_MASKS conflict.cc dt_darkroom TIFF::TIFF)
  dt_gtk_run(MODULES_MASKS_2X env GDK_SCALE=2 $<TARGET_FILE:test_MODULES_MASKS>)
endif()
