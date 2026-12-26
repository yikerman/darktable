/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/masks/outline.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt
{
void
trace_shape (cairo_t *cr, const drawn_shape &shape,
             const edit_projection &view, const canvas_transform &map)
{
  const auto position
      = [&] (mask_point p) { return map.forward (view.forward (p)); };
  const auto d = view.bounds;
  const double side = std::min (d.width, d.height);
  const auto line = [&] (mask_point center, double dx, double dy, double angle)
    {
      const double x = (dx * std::cos (angle) - dy * std::sin (angle)) * side;
      const double y = (dy * std::cos (angle) + dx * std::sin (angle)) * side;
      const auto p = position (
          { float (center.x + x / d.width), float (center.y + y / d.height) });
      cairo_line_to (cr, p.x, p.y);
    };
  const auto oval = [&] (mask_point center, double rx, double ry, double angle)
    {
      cairo_new_sub_path (cr);
      for (int i = 0; i < 128; ++i)
        {
          const double a = i * std::numbers::pi / 64;
          line (center, rx * std::cos (a), ry * std::sin (a), angle);
        }
      cairo_close_path (cr);
    };
  if (const auto *e = std::get_if<ellipse> (&shape))
    oval (e->center, e->rx, e->ry, e->angle);
  else if (const auto *s = std::get_if<stroke> (&shape))
    {
      for (const auto &v : stroke_outline (*s, d))
        {
          const auto p = position (
              { (v.x + .5f - d.x) / d.width, (v.y + .5f - d.y) / d.height });
          cairo_line_to (cr, p.x, p.y);
        }
      if (s->closed)
        cairo_close_path (cr);
      else
        {
          const auto &end = s->knots.back ();
          oval (end.point, end.radius, end.radius, 0);
        }
    }
  else
    {
      const auto &g = std::get<gradient> (shape);
      for (int i = -32; i <= 32; i++)
        {
          const double t = i / 32.;
          line (g.center, t, -g.curvature * t * t, g.angle);
        }
      cairo_new_sub_path (cr);
      line (g.center, 0, 0, g.angle);
      line (g.center, 0, -g.width, g.angle);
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
