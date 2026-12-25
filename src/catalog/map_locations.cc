/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/map_regions.h"

#include <cmath>

namespace dt::geo
{
bool
contains (const region &area, point p)
{
  // work in the local longitude interval, even when the region crosses 180
  // degrees
  const auto &points = area.vertices;
  const auto first = points.front ();
  const auto lon = [&] (point v)
    { return std::remainder (v.longitude - first.longitude, 360.); };
  const double x = lon (p), y = p.latitude;
  if (area.kind != shape::polygon)
    {
      const double w = lon (points[1]),
                   h = points[1].latitude - first.latitude;
      const double u = 2 * x / w - 1, v = 2 * (y - first.latitude) / h - 1;
      if (area.kind == shape::ellipse)
        return u * u + v * v <= 1;
      return std::abs (u) <= 1 && std::abs (v) <= 1;
    }

  bool inside = false;
  point a = points.back ();
  for (const auto b : points)
    {
      const double ax = lon (a), bx = lon (b);
      const double cross = (bx - ax) * (y - a.latitude)
                           - (b.latitude - a.latitude) * (x - ax);
      if (cross == 0 && (x - ax) * (x - bx) <= 0
          && (y - a.latitude) * (y - b.latitude) <= 0)
        return true;
      if ((a.latitude > y) != (b.latitude > y)
          && ((cross > 0) == (b.latitude > a.latitude)))
        inside = !inside;
      a = b;
    }
  return inside;
}
}
