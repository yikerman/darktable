/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <gtk/gtk.h>

static void _activate(GtkApplication *application, gpointer)
{
  GtkWindow *window = gtk_application_get_active_window(application);
  if(!window)
  {
    window = GTK_WINDOW(gtk_application_window_new(application));
    gtk_window_set_title(window, "darktable");
    gtk_window_set_default_size(window, 1024, 720);
  }
  gtk_window_present(window);
}

int main(int argc, char **argv)
{
  GtkApplication *application = gtk_application_new("org.darktable.darktable", G_APPLICATION_DEFAULT_FLAGS);
  const char *close_keys[] = { "<Control>w", nullptr };
  gtk_application_set_accels_for_action(application, "window.close", close_keys);
  g_signal_connect(application, "activate", G_CALLBACK(_activate), nullptr);
  const int status = g_application_run(G_APPLICATION(application), argc, argv);
  g_object_unref(application);
  return status;
}
