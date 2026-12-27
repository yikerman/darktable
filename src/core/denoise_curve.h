/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <algorithm>
#include <cmath>
#include <span>

namespace dt
{
// the end knots are repeated for the Catmull-Rom slopes
inline float
denoise_curve (std::span<const float> values, double x)
{
  const int end = int (values.size ()) - 1;
  const int i = std::min (int (end * x), end - 1);
  const double u = end * x - i;
  const float a = values[std::max (0, i - 1)], b = values[i],
              c = values[i + 1], d = values[std::min (end, i + 2)];
  const double cubic = 3 * (b - c) + d - a;
  const double quadratic = 2 * a - 5 * b + 4 * c - d;
  const double value = b + .5 * u * ((c - a) + u * (quadratic + u * cubic));
  return float (std::clamp (value, 0., 1.));
}

inline void
brush_denoise (std::span<float> values, double x, double y, double radius)
{
  for (std::size_t i = 0; i < values.size (); ++i)
    {
      const double t = (x - double (i) / (values.size () - 1)) / radius;
      values[i] = float (std::lerp (double (values[i]), y, std::exp (-t * t)));
    }
}
}
