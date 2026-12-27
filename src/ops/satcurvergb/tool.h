/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/curve.h"
#include <algorithm>

namespace dt::ops
{
struct saturation_curve
{
  curve_points &points;
  static constexpr double spacing = .0025;
  int
  nearest (knot p) const
  {
    int hit = -1;
    double best = .05 * .05;
    for (int i = 0; i < int (points.size ()); ++i)
      {
        const double x = p.x - points[i].x, y = p.y - points[i].y;
        if (x * x + y * y < best)
          {
            best = x * x + y * y;
            hit = i;
          }
      }
    return hit;
  }

  int
  insert (double x) const
  {
    const auto it = std::ranges::lower_bound (points, x, {}, &knot::x);
    if (points.size () == max_curve_points
        || (it != points.end () && it->x - x < spacing)
        || (it != points.begin () && x - (it - 1)->x < spacing))
      return -1;
    const auto y = spline (points, interpolation::monotone_hermite, x);
    const int index = int (it - points.begin ());
    points.insert (it, { x, std::clamp (y, 0., 1.) });
    return index;
  }

  void
  move (int index, knot p) const
  {
    if (!index)
      p.x = 0;
    else if (index + 1 == int (points.size ()))
      p.x = 1;
    else
      {
        const double low = points[index - 1].x + spacing,
                     high = points[index + 1].x - spacing;
        p.x = low <= high ? std::clamp (p.x, low, high) : points[index].x;
      }
    points[index] = p;
  }

  void
  remove (int index, bool keep) const
  {
    if (keep || points.size () == 2)
      points[index].y = .5;
    else
      points.erase (points.begin () + index);
  }
};
}
