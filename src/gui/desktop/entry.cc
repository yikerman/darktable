/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gui/desktop/theme.h"
#include "gui/workspace.hpp"

static void _startup(GtkApplication *, gpointer)
{
  const auto error = dt::apply_theme(gdk_display_get_default());
  if(!error.empty()) g_warning("%s", error.c_str());
}

static void _activate(GtkApplication *application, gpointer)
{
  GtkWindow *window = gtk_application_get_active_window(application);
  if(!window)
  {
    window = dt::open_window(application, "darktable");
    dt::show_workspace(window, gtk_drawing_area_new());
  }
  gtk_window_present(window);
}

int main(int argc, char **argv)
{
  GtkApplication *application = gtk_application_new("org.darktable.darktable", G_APPLICATION_DEFAULT_FLAGS);
  const char *close_keys[] = { "<Control>w", nullptr };
  gtk_application_set_accels_for_action(application, "window.close", close_keys);
  g_signal_connect(application, "startup", G_CALLBACK(_startup), nullptr);
  g_signal_connect(application, "activate", G_CALLBACK(_activate), nullptr);
  const int status = g_application_run(G_APPLICATION(application), argc, argv);
  g_object_unref(application);
  return status;
}
