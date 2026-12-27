/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <span>
#include <vector>

namespace dt
{
struct knot
{
  double x, y;
  bool operator== (const knot &) const = default;
};

using curve_points = std::vector<knot>;

enum class interpolation
{
  cubic_spline,
  catmull_rom,
  monotone_hermite,
  linear
};

inline constexpr std::size_t max_curve_points = 20;

// distinct abscissas must survive the saved float representation
inline bool
valid_curve_points (const curve_points &points, std::size_t minimum)
{
  if (points.size () < minimum || points.size () > max_curve_points)
    return false;
  float previous = -1;
  for (auto p : points)
    {
      if (!(float (p.x) > previous && p.x >= 0 && p.x <= 1 && p.y >= 0
            && p.y <= 1))
        return false;
      previous = float (p.x);
    }
  return true;
}

inline bool
valid_curve (const curve_points &points)
{
  return valid_curve_points (points, 2);
}

// V2 uses flat tangents at extrema and supports periodic coordinates
enum class curve_sampling
{
  classic,
  bounded,
  periodic
};

double spline (const curve_points &, interpolation, double x,
               curve_sampling = curve_sampling::classic);
void sample_curve (const curve_points &, interpolation, std::span<float> table,
                   curve_sampling = curve_sampling::classic, double gain = 1);
std::array<float, 3> curve_fit (std::span<const float> table, double endpoint,
                                bool mirror = false);
}
