dt_gtk_test(GTK_THEME theme.cc dt_theme dt_bauhaus dt_shell)
dt_gtk_run(GTK_THEME_2X env GDK_SCALE=2 $<TARGET_FILE:test_GTK_THEME>)
