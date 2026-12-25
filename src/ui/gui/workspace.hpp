/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <functional>
#include <gtk/gtk.h>

namespace dt
{
// widgets are borrowed from the window until its workspace is replaced
struct workspace
{
  GtkBox *toolbar, *left, *right, *bottom;
  GtkWidget *center;

  void show_sidebar (GtkBox *side, bool visible) const;
  bool sidebar_visible (GtkBox *side) const;
  int sidebar_width (GtkBox *side) const;
  void
  set_sidebar_width (GtkBox *side,
                     int width) const; // at once, or with the first layout
};

GtkWindow *open_window (GtkApplication *app, const char *title);
workspace show_workspace (GtkWindow *window, GtkWidget *center);
void move_panel (GtkWidget *panel, GtkBox *destination);
void next_frame (GtkWidget *receiver, std::function<void ()> run);
}
