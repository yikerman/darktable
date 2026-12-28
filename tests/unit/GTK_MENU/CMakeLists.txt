dt_gtk_test(GTK_MENU prompts.cc dt_dialogs dt_shell)
dt_gtk_run(GTK_MENU_2X env GDK_SCALE=2 $<TARGET_FILE:test_GTK_MENU>)
