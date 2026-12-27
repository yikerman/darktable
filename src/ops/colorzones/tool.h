/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/analysis.h"
#include "settings.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace dt::ops
{
struct zone_range
{
  double low, center, high;

  zone_range (const picker_values &reading, zone_axis channel)
  {
    const auto coordinate = [channel] (const std::array<float, 3> &lch)
      {
        switch (channel)
          {
          case zone_axis::lightness:
            return lch[0] / 100.;
          case zone_axis::chroma:
            return lch[1] / (128 * std::numbers::sqrt2);
          case zone_axis::hue:
            return double (lch[2]);
          }
        std::unreachable ();
      };
    low = coordinate (reading.minimum);
    center = coordinate (reading.mean);
    high = coordinate (reading.maximum);
  }
};

struct zone_curve
{
  curve_points &points;
  bool periodic;
  static constexpr double spacing = .0025;

  zone_curve (colorzones_settings &p, int axis)
      : points (p.curves[axis]), periodic (p.channel == zone_axis::hue)
  {
  }

  int
  nearest (knot at, double radius, bool horizontal = false) const
  {
    double best = horizontal ? 2 : radius;
    int selected = -1;
    for (int i = 0; i < int (points.size ()); ++i)
      {
        const double dx = points[i].x - at.x;
        const double d
            = horizontal ? std::abs (dx) : std::hypot (dx, points[i].y - at.y);
        if (d < best)
          {
            selected = i;
            best = d;
          }
      }
    return selected;
  }

  int
  insert (knot point)
  {
    const auto next = std::ranges::lower_bound (points, point.x, {}, &knot::x);
    if (points.size () == max_curve_points
        || (next != points.end () && next->x - point.x <= spacing)
        || (next != points.begin () && point.x - (next - 1)->x <= spacing)
        || (periodic
            && (1 + point.x - points.back ().x < spacing
                || 1 + points.front ().x - point.x < spacing)))
      return -1;
    const auto i = int (next - points.begin ());
    points.insert (next, point);
    return i;
  }

  void
  move (int i, knot delta)
  {
    auto &point = points[i];
    double x = std::clamp (point.x + delta.x, 0., 1.);
    if (periodic && points.size () > 1)
      {
        if (i == 0)
          x = std::max (x, points.back ().x + spacing - 1);
        if (i + 1 == int (points.size ()))
          x = std::min (x, points.front ().x + 1 - spacing);
      }
    if ((i && x - points[i - 1].x <= spacing)
        || (i + 1 < int (points.size ()) && points[i + 1].x - x <= spacing))
      return;
    point = { x, std::clamp (point.y + delta.y, 0., 1.) };
  }

  void
  remove (int i, bool neutral)
  {
    if (neutral)
      points[i].y = .5;
    else if (points.size () == 1)
      points.front () = { .5, .5 };
    else
      points.erase (points.begin () + i);
  }

  void
  brush (knot at, double radius)
  {
    for (auto &point : points)
      {
        const double d = (at.x - point.x) / radius;
        point.y = std::lerp (point.y, at.y, std::exp (-d * d));
      }
  }

  void
  create (zone_range range, int direction)
  {
    // picked curves always start at the default quarter points, even on L and
    // C
    points = colorzones_settings{}.neutral ();
    const auto add = [&] (double x, int weight)
      {
        if (x > 0 && x < 1)
          insert ({ x, .5 + weight * direction * .1 });
      };
    add (range.low - .02, 0);
    add (range.low, 1);
    add (range.center, 2);
    add (range.high, 1);
    add (range.high + .02, 0);
  }
};
}
