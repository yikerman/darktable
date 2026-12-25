/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/grid.h"
#include "gui/desktop/input.h"
#include "views/render_view.h"

#include <gtk/gtk.h>

namespace dt
{
struct canvas_transform
{
  pixel_rect bounds;
  sample_grid grid;
  pixel_point origin;
  double scale;

  // global frame sample centers <-> logical widget coordinates
  pixel_point forward(pixel_point sample) const;
  pixel_point reverse(pixel_point widget) const;
};

using canvas_overlay = std::function<void(GtkSnapshot *, const canvas_transform &)>;

GdkTexture *frame_texture(const render_frame &frame);
// premultiplied sRGB for Cairo display composition
std::shared_ptr<cairo_surface_t> texture_surface(GdkTexture *texture);
GtkWidget *image_canvas(const char *label, std::shared_ptr<render_view> view);
void bind_canvas(GtkWidget *canvas, std::shared_ptr<render_view> view);
bool present_canvas(GtkWidget *canvas);
void set_canvas_overlay(GtkWidget *canvas, canvas_overlay overlay);
using canvas_drag = std::function<bool(drag_phase, pointer_sample)>;
void set_canvas_drag(GtkWidget *canvas, canvas_drag tool);
std::optional<canvas_transform> canvas_mapping(GtkWidget *canvas);
void pan_canvas(GtkWidget *canvas, double dx, double dy);
void zoom_canvas(GtkWidget *canvas, pixel_point anchor, double factor);
void fit_canvas(GtkWidget *canvas);
}
