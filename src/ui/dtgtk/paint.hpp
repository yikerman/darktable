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
// borrowed for one draw in logical coordinates. scale is for selecting
// raster resources, GTK already scales the drawing surface.
struct paint_context
{
  cairo_t *cr;
  int width, height, scale;
  GdkRGBA color;
  GtkStateFlags state;
};

using painter = std::function<void (const paint_context &)>;

// a null label marks decorative content inside an accessible control
GtkWidget *drawing_area (const char *label, int width, int height,
                         painter draw,
                         GtkAccessibleRole role = GTK_ACCESSIBLE_ROLE_IMG);
void paint_presets (const paint_context &ctx);
void paint_reset (const paint_context &ctx);
void paint_instances (const paint_context &ctx);
GtkWidget *icon_button (const char *label, painter draw);
GtkWidget *toggle_button (const char *label, painter draw);
}
