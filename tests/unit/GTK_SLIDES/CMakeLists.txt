dt_gtk_test(GTK_SLIDES slides.cc dt_slideshow dt_files TIFF::TIFF)
dt_gtk_run(GTK_SLIDES_2X env GDK_SCALE=2 $<TARGET_FILE:test_GTK_SLIDES>)
