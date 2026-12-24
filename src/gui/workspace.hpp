/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <gtk/gtk.h>
#include <functional>

namespace dt
{
// widgets are borrowed from the window until its workspace is replaced
struct workspace
{
  GtkBox *toolbar, *left, *right, *bottom;
  GtkWidget *center;

  void show_sidebar(GtkBox *side, bool visible) const;
};

GtkWindow *open_window(GtkApplication *app, const char *title);
workspace show_workspace(GtkWindow *window, GtkWidget *center);
void move_panel(GtkWidget *panel, GtkBox *destination);
void next_frame(GtkWidget *receiver, std::function<void()> run);
}
