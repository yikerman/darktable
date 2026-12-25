/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cairo.h>
#include <span>
#include <vector>

namespace dt
{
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

void draw_guides (cairo_t *cr, const guide_settings &guide, double x, double y,
                  double width, double height,
                  const overlay_color &color = {});
}
