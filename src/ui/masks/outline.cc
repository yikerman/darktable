/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/outline.hpp"

#include <algorithm>

namespace dt
{
void
trace_shape (cairo_t *cr, const drawn_shape &shape,
             const edit_projection &view, const canvas_transform &map)
{
  const auto position
      = [&] (mask_point p) { return map.forward (view.forward (p)); };
  const double side
      = std::min (view.bounds.width, view.bounds.height) * map.scale;
  if (auto *e = std::get_if<ellipse> (&shape))
    {
      const auto p = position (e->center);
      cairo_save (cr);
      cairo_translate (cr, p.x, p.y);
      cairo_rotate (cr, e->angle);
      cairo_scale (cr, side * e->rx, side * e->ry);
      cairo_arc (cr, 0, 0, 1, 0, 2 * G_PI);
      cairo_restore (cr);
    }
  else if (auto *s = std::get_if<stroke> (&shape))
    {
      for (const auto &k : s->knots)
        {
          const auto p = position (k.point);
          cairo_line_to (cr, p.x, p.y);
        }
      if (s->closed)
        cairo_close_path (cr);
      else
        {
          const auto &end = s->knots.back ();
          const auto p = position (end.point);
          cairo_new_sub_path (cr);
          cairo_arc (cr, p.x, p.y, end.radius * side, 0, 2 * G_PI);
        }
    }
  else if (auto *g = std::get_if<gradient> (&shape))
    {
      const auto p = position (g->center);
      cairo_save (cr);
      cairo_translate (cr, p.x, p.y);
      cairo_rotate (cr, g->angle);
      cairo_move_to (cr, -side, 0);
      cairo_line_to (cr, side, 0);
      cairo_move_to (cr, 0, 0);
      cairo_line_to (cr, 0, -g->width * side);
      cairo_restore (cr);
    }
}

void
paint_trace (cairo_t *cr, double strength)
{
  cairo_set_source_rgba (cr, 0, 0, 0, .65 * strength);
  cairo_set_line_width (cr, 3);
  cairo_stroke_preserve (cr);
  cairo_set_source_rgba (cr, 1, 1, 1, .9 * strength);
  cairo_set_line_width (cr, 1);
  cairo_stroke (cr);
}
}
