/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/guides.hpp"

#include <algorithm>
#include <cmath>
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt
{
using std::numbers::pi;

std::span<const char *const>
guide_names ()
{
  static constexpr const char *names[]{ N_ ("grid"),
                                        N_ ("rules of thirds"),
                                        N_ ("metering"),
                                        N_ ("perspective"),
                                        N_ ("diagonal method"),
                                        N_ ("harmonious triangles"),
                                        N_ ("golden sections"),
                                        N_ ("golden spiral"),
                                        N_ ("golden spiral sections"),
                                        N_ ("golden mean (all guides)") };
  return names;
}

static void
_grid (guide_shape &s, const guide_settings &g, double w, double h)
{
  const auto lines = [&] (int count, auto add)
    {
      const int cells = 1 + g.subdivisions, n = (1 + count) * cells;
      for (int i = 1; i < n; ++i)
        add (i % cells ? s.minor : s.lines, double (i) / n);
    };
  lines (g.horizontal, [&] (auto &to, double at)
           { to.push_back ({ 0, at * h, w, at * h }); });
  lines (g.vertical, [&] (auto &to, double at)
           { to.push_back ({ at * w, 0, at * w, h }); });
}

static void
_metering (guide_shape &s, double w, double h)
{
  const double size = .02 * std::min (w, h);
  // every fourth tick is longer, every twelfth longest, and the middle one
  // crosses the picture
  const auto reach = [size] (int from_middle, double half)
    {
      return !from_middle            ? half
             : from_middle % 12 == 0 ? 2.25 * size
             : from_middle % 4 == 0  ? 1.5 * size
                                     : size;
    };
  for (int i = -24; i <= 24; ++i)
    {
      const double x = w * (i + 24) / 48, r = reach (i, h / 2);
      s.lines.push_back ({ x, h / 2 - r, x, h / 2 + r });
    }
  for (int i = -16; i <= 16; ++i)
    {
      const double y = h * (i + 16) / 32, r = reach (i, w / 2);
      s.lines.push_back ({ w / 2 - r, y, w / 2 + r, y });
    }
  for (const int i : { 1, 2, 4, 5 })
    for (const int j : { 1, 2, 4, 5 })
      {
        const double x = w * i / 6, y = h * j / 6, r = size / 2;
        s.lines.push_back ({ x - r, y, x + r, y });
        s.lines.push_back ({ x, y - r, x, y + r });
      }
}

static void
_golden (guide_shape &s, guide_kind kind, double w, double h)
{
  struct box
  {
    double x, y, width, height;
    double
    right () const
    {
      return x + width;
    }
    double
    bottom () const
    {
      return y + height;
    }
  };
  constexpr double part = 1 / std::numbers::phi;
  const bool all = kind == guide_kind::golden_mean;
  if (all || kind == guide_kind::golden_sections)
    for (const double at : { part, 1 - part })
      {
        s.lines.push_back ({ 0, at * h, w, at * h });
        s.lines.push_back ({ at * w, 0, at * w, h });
      }
  if (kind == guide_kind::golden_sections)
    return;

  // each box is the golden part of what the previous ones leave
  const box a{ 0, 0, part * w, h };
  const box b{ a.right (), h - part * h, w - a.width, part * h };
  const box c{ w - part * b.width, 0, part * b.width, h - b.height };
  const box d{ b.x, 0, c.x - b.x, part * c.height };
  const box e{ d.x, d.bottom (), part * d.width, c.height - d.height };
  const box f{ e.right (), e.bottom () - part * e.height, c.x - e.right (),
               part * e.height };
  const box g{ f.right () - part * f.width, d.bottom (), part * f.width,
               e.height - f.height };
  if (all || kind == guide_kind::golden_spiral_sections)
    s.lines.insert (s.lines.end (),
                    { { a.right (), 0, a.right (), h },
                      { b.x, b.y, b.right (), b.y },
                      { c.x, c.y, c.x, c.bottom () },
                      { d.x, d.bottom (), d.right (), d.bottom () },
                      { e.right (), e.y, e.right (), e.bottom () },
                      { f.x, f.y, f.right (), f.y },
                      { g.x, g.y, g.x, g.bottom () } });
  if (all || kind == guide_kind::golden_spiral)
    s.arcs = { { a.right (), a.y, a.width, a.height, pi / 2, pi },
               { b.x, b.y, b.width, b.height, 0, pi / 2 },
               { c.x, c.bottom (), c.width, c.height, 1.5 * pi, 2 * pi },
               { d.right (), d.bottom (), d.width, d.height, pi, 1.5 * pi },
               { e.right (), e.y, e.width, e.height, pi / 2, pi },
               { f.x, f.y, f.width, f.height, 0, pi / 2 },
               { g.x, g.bottom (), g.width, g.height, 1.5 * pi, 2 * pi },
               { g.x, g.bottom (), f.width - g.width, g.height, 7 * pi / 6,
                 1.5 * pi } };
}

guide_shape
guide_geometry (const guide_settings &guide, double w, double h)
{
  guide_shape s;
  switch (guide.kind)
    {
    case guide_kind::grid:
      _grid (s, guide, w, h);
      break;
    case guide_kind::thirds:
      for (const double at : { 1. / 3, 2. / 3 })
        {
          s.lines.push_back ({ at * w, 0, at * w, h });
          s.lines.push_back ({ 0, at * h, w, at * h });
        }
      break;
    case guide_kind::metering:
      _metering (s, w, h);
      break;
    case guide_kind::perspective:
      for (int i = 0; i < 8; ++i)
        {
          const double reach = std::hypot (w, h) / 2,
                       x = reach * std::cos (i * pi / 8),
                       y = reach * std::sin (i * pi / 8);
          s.lines.push_back ({ w / 2 - x, h / 2 - y, w / 2 + x, h / 2 + y });
        }
      break;
    case guide_kind::diagonal:
      {
        // the bisectors of the four corners
        const double r = std::min (w, h);
        s.lines = { { 0, 0, r, r },
                    { w, 0, w - r, r },
                    { 0, h, r, h - r },
                    { w, h, w - r, h - r } };
        break;
      }
    case guide_kind::triangles:
      // one diagonal and its perpendiculars through the other corners
      s.lines = { { 0, 0, w, h },
                  { 0, h, h * h / w, 0 },
                  { w, 0, w - h * h / w, h } };
      break;
    default:
      _golden (s, guide.kind, w, h);
    }

  for (auto *lines : { &s.lines, &s.minor })
    for (auto &l : *lines)
      {
        if (guide.flip_x)
          {
            l.x0 = w - l.x0;
            l.x1 = w - l.x1;
          }
        if (guide.flip_y)
          {
            l.y0 = h - l.y0;
            l.y1 = h - l.y1;
          }
      }
  for (auto &a : s.arcs)
    {
      if (guide.flip_x)
        a = { w - a.x, a.y, a.rx, a.ry, pi - a.to, pi - a.from };
      if (guide.flip_y)
        a = { a.x, h - a.y, a.rx, a.ry, -a.to, -a.from };
    }
  return s;
}

void
overlay_color::set (cairo_t *cr, bool bright, double alpha) const
{
  const double value = bright ? .5 + .5 * contrast : .5 - .5 * contrast;
  cairo_set_source_rgba (cr, red * value, green * value, blue * value, alpha);
}

void
draw_guides (cairo_t *cr, const guide_settings &guide, double x, double y,
             double width, double height, const overlay_color &color)
{
  const auto shape = guide_geometry (guide, width, height);
  cairo_save (cr);
  cairo_rectangle (cr, x, y, width, height);
  cairo_clip (cr);
  cairo_translate (cr, x, y);
  cairo_set_line_width (cr, 1);
  const auto trace = [cr] (const std::vector<guide_line> &lines)
    {
      for (const auto &l : lines)
        {
          cairo_move_to (cr, l.x0, l.y0);
          cairo_line_to (cr, l.x1, l.y1);
        }
    };
  const auto stroke = [&] (double dark, double bright)
    {
      constexpr double dash = 5;
      cairo_set_dash (cr, nullptr, 0, 0);
      color.set (cr, false, dark);
      cairo_stroke_preserve (cr);
      cairo_set_dash (cr, &dash, 1, 0);
      color.set (cr, true, bright);
      cairo_stroke (cr);
    };
  trace (shape.minor);
  stroke (.3, .3);
  trace (shape.lines);
  for (const auto &a : shape.arcs)
    {
      cairo_save (cr);
      cairo_translate (cr, a.x, a.y);
      cairo_scale (cr, a.rx, a.ry);
      cairo_new_sub_path (cr);
      cairo_arc (cr, 0, 0, 1, a.from, a.to);
      cairo_restore (cr);
    }
  if (guide.kind == guide_kind::grid)
    stroke (.5, .5);
  else
    stroke (.8, 1);
  cairo_restore (cr);
}
}
