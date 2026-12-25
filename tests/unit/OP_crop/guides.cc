/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/guides.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <source_location>

using namespace dt;

static void
check (bool valid, std::source_location at = std::source_location::current ())
{
  if (valid)
    return;
  std::fprintf (stderr, "failed at line %u\n", at.line ());
  std::exit (1);
}

constexpr double w = 600, h = 400;
struct point
{
  double x, y;
};
static bool
_near (point a, point b)
{
  return std::hypot (a.x - b.x, a.y - b.y) < 1e-9;
}
static point
_on (const guide_arc &a, double angle)
{
  return { a.x + a.rx * std::cos (angle), a.y + a.ry * std::sin (angle) };
}
static bool
_has (const std::vector<guide_line> &lines, guide_line l)
{
  return std::ranges::any_of (
      lines,
      [l] (const guide_line &m)
        {
          return (_near ({ l.x0, l.y0 }, { m.x0, m.y0 })
                  && _near ({ l.x1, l.y1 }, { m.x1, m.y1 }))
                 || (_near ({ l.x0, l.y0 }, { m.x1, m.y1 })
                     && _near ({ l.x1, l.y1 }, { m.x0, m.y0 }));
        });
}

int
main ()
{
  const auto shape = [] (guide_kind kind, double width = w, double height = h)
    { return guide_geometry ({ kind }, width, height); };
  check (guide_names ().size () == 10);

  const auto grid = guide_geometry ({ .kind = guide_kind::grid,
                                      .horizontal = 2,
                                      .vertical = 1,
                                      .subdivisions = 1 },
                                    w, h);
  check (grid.lines.size () == 3 && grid.minor.size () == 5
         && _has (grid.lines, { 0, h / 3, w, h / 3 })
         && _has (grid.lines, { 0, 2 * h / 3, w, 2 * h / 3 })
         && _has (grid.lines, { 300, 0, 300, h })
         && _has (grid.minor, { 150, 0, 150, h })
         && _has (grid.minor, { 0, h / 6, w, h / 6 }));
  const auto thirds = shape (guide_kind::thirds);
  check (thirds.lines.size () == 4 && _has (thirds.lines, { 200, 0, 200, h })
         && _has (thirds.lines, { 0, 2 * h / 3, w, 2 * h / 3 }));

  // lines at 45 degrees from each corner, in both orientations
  for (const auto [x, y] : { point{ w, h }, { h, w } })
    {
      const auto s = shape (guide_kind::diagonal, x, y);
      check (s.lines.size () == 4 && _has (s.lines, { 0, 0, h, h })
             && _has (s.lines, { x, y, x - h, y - h }));
    }
  const auto triangles = shape (guide_kind::triangles);
  check (_has (triangles.lines, { 0, 0, w, h }));
  for (const auto &l : std::span (triangles.lines).subspan (1))
    check (std::abs ((l.x1 - l.x0) * w + (l.y1 - l.y0) * h) < 1e-6);
  check (_has (
      guide_geometry ({ .kind = guide_kind::triangles, .flip_x = true }, w, h)
          .lines,
      { w, 0, 0, h }));
  const auto rays = shape (guide_kind::perspective);
  check (rays.lines.size () == 8
         && _has (rays.lines, { 300 - std::hypot (300, 200), 200,
                                300 + std::hypot (300, 200), 200 }));

  const auto metering = shape (guide_kind::metering);
  check (metering.lines.size () == 49 + 33 + 32
         && _has (metering.lines, { 300, 0, 300, h })
         && _has (metering.lines, { 0, 200, w, 200 })
         && _has (metering.lines, { 0, 200 - 18, 0, 200 + 18 })
         && _has (metering.lines, { 50, 200 - 12, 50, 200 + 12 })
         && _has (metering.lines, { 12.5, 192, 12.5, 208 })
         && _has (metering.lines, { 300 - 18, 50, 300 + 18, 50 }));

  const double part = (std::sqrt (5) - 1) / 2;
  const auto sections = shape (guide_kind::golden_sections);
  check (sections.lines.size () == 4
         && _has (sections.lines, { part * w, 0, part * w, h })
         && _has (sections.lines, { 0, (1 - part) * h, w, (1 - part) * h }));
  // the spiral is continuous, and tangent to the edges of the picture
  const auto spiral = shape (guide_kind::golden_spiral);
  check (spiral.arcs.size () == 8
         && _near (_on (spiral.arcs[0], spiral.arcs[0].from), { part * w, h })
         && _near (_on (spiral.arcs[0], spiral.arcs[0].to), { 0, 0 }));
  const point joints[]{ { part * w, h },
                        { w, (1 - part) * h },
                        { _on (spiral.arcs[3], spiral.arcs[3].to) } };
  check (_near (_on (spiral.arcs[1], spiral.arcs[1].to), joints[0])
         && _near (_on (spiral.arcs[1], spiral.arcs[1].from), joints[1])
         && _near (_on (spiral.arcs[2], spiral.arcs[2].to), joints[1])
         && _near (_on (spiral.arcs[2], spiral.arcs[2].from), joints[2])
         && std::abs (joints[2].y) < 1e-9);
  const auto &a = spiral.arcs;
  check (_near (_on (a[3], a[3].from), _on (a[4], a[4].to))
         && _near (_on (a[4], a[4].from), _on (a[5], a[5].to))
         && _near (_on (a[5], a[5].from), _on (a[6], a[6].to))
         && _near (_on (a[6], a[6].from), _on (a[7], a[7].to)));
  for (const bool x : { false, true })
    {
      const auto flipped = guide_geometry (
          { .kind = guide_kind::golden_spiral, .flip_x = x, .flip_y = !x }, w,
          h);
      for (std::size_t i = 0; i < a.size (); ++i)
        {
          const auto p = _on (a[i], a[i].from);
          const auto q = _on (flipped.arcs[i], flipped.arcs[i].to);
          check (_near (q, x ? point{ w - p.x, p.y } : point{ p.x, h - p.y })
                 && flipped.arcs[i].from < flipped.arcs[i].to);
        }
    }
  const auto all = shape (guide_kind::golden_mean);
  check (all.lines.size () == 4 + 7 && all.arcs.size () == 8);

  // nothing leaves the box, and lines show on black as on white
  for (const double back : { 0., 1. })
    for (std::size_t kind = 0; kind < guide_names ().size (); ++kind)
      {
        auto *surface
            = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, 80, 60);
        auto *cr = cairo_create (surface);
        cairo_set_source_rgb (cr, back, back, back);
        cairo_paint (cr);
        draw_guides (cr, { guide_kind (kind) }, 10, 10, 60, 40);
        cairo_destroy (cr);
        cairo_surface_flush (surface);
        const auto *data = cairo_image_surface_get_data (surface);
        int marked = 0;
        for (int y = 0; y < 60; ++y)
          for (int x = 0; x < 80; ++x)
            {
              const bool changed
                  = std::abs (data[y * cairo_image_surface_get_stride (surface)
                                   + 4 * x]
                              - 255 * back)
                    > 20;
              marked += changed;
              check (!changed || (x >= 10 && x < 70 && y >= 10 && y < 50));
            }
        check (marked > 40);
        cairo_surface_destroy (surface);
      }
}
