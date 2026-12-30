if(BUILD_DESKTOP)
  dt_gtk_test(PRINT_LAYOUT defaults.cc dt_print_view)
  dt_gtk_run(PRINT_LAYOUT_2X env GDK_SCALE=2 $<TARGET_FILE:test_PRINT_LAYOUT>)
endif()
