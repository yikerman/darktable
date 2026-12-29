/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/settings.hpp"

#include <array>
#include <cairo.h>
#include <span>
#include <vector>

namespace dt
{
struct paint_context;
void paint_guide_grid (const paint_context &ctx);

enum class guide_kind
{
  grid,
  thirds,
  metering,
  perspective,
  diagonal,
  triangles,
  golden_sections,
  golden_spiral,
  golden_spiral_sections,
  golden_mean
};

// untranslated, in the order of guide_kind
std::span<const char *const> guide_names ();

struct guide_settings
{
  guide_kind kind = guide_kind::thirds;
  bool flip_x = false, flip_y = false;
  int horizontal = 3, vertical = 3, subdivisions = 3; // lines of the grid
};

extern const setting<bool> show_guides, show_guide_controls;
extern const setting<int> guide_type, guide_horizontal, guide_vertical,
    guide_subdivisions, guide_color;
extern const std::array<setting<int>, 5> guide_flips;
extern const setting<double> guide_contrast;

guide_settings current_guides (const settings_store &settings);

struct guide_line
{
  double x0, y0, x1, y1;
};
// angles run clockwise from the right, as in cairo with y downwards
struct guide_arc
{
  double x, y, rx, ry, from, to;
};

struct guide_shape
{
  std::vector<guide_line> lines{}, minor{};
  std::vector<guide_arc> arcs{};
};

// from the top left corner of a box, in its unit. lines can continue outside
// of it
guide_shape guide_geometry (const guide_settings &guide, double width,
                            double height);

// overlays keep their contrast on any photograph by a dark and a bright part
struct overlay_color
{
  double red = 1, green = 1, blue = 1, contrast = .5;
  void set (cairo_t *cr, bool bright, double alpha) const;
};

overlay_color current_guide_color (const settings_store &settings);

const setting<bool> *guide_autoshow (std::string_view operation);
bool guides_visible (const settings_store &settings,
                     std::string_view operation);

GtkWidget *guide_options (settings_store &settings,
                          std::function<void ()> redraw,
                          std::function<bool ()> active = {});
struct guide_controls
{
  GtkWidget *widget;
  GtkCheckButton *toggle;
  const setting<bool> *key;
  void refresh (const settings_store &settings) const;
};
guide_controls module_guide_controls (settings_store &settings,
                                      const setting<bool> &key,
                                      std::function<void ()> redraw,
                                      std::function<bool ()> active);

void draw_guides (cairo_t *cr, const guide_settings &guide, double x, double y,
                  double width, double height,
                  const overlay_color &color = {});
}
