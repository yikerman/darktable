/*
    This file is part of darktable,
    Copyright (C) 2023-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/matrix.h"
#include "runtime/point.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dt::ops
{
struct primary_xy
{
  double x, y;

  primary_xy
  operator- (primary_xy other) const
  {
    return { x - other.x, y - other.y };
  }
};

class primary_triangle
{
public:
  explicit primary_triangle (const working_matrices &profile)
  {
    const auto &xyz = profile.to_xyz;
    for (std::size_t i = 0; i != vertices.size (); ++i)
      vertices[i] = chromaticity (xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2]);
    const auto &d50 = *cmsD50_XYZ ();
    white = chromaticity (d50.X, d50.Y, d50.Z);
  }

  primary_xy
  whitepoint () const
  {
    return white;
  }

  primary_xy
  rotated (std::size_t primary, double angle, double scale) const
  {
    const auto start = vertices[primary] - white;
    const auto hue = std::atan2 (start.y, start.x) + angle;
    const primary_xy ray{ std::cos (hue), std::sin (hue) };
    // angles are measured at white, purity from white to the gamut edge
    auto extent = std::numeric_limits<double>::infinity ();
    for (std::size_t i = 0; i != vertices.size (); ++i)
      {
        const auto a = vertices[i];
        const auto edge = vertices[(i + 1) % vertices.size ()] - a;
        const auto denominator = cross (ray, edge);
        if (denominator != 0)
          {
            const auto distance = cross (a - white, edge) / denominator;
            if (distance >= 0)
              extent = std::min (extent, distance);
          }
      }
    return { white.x + scale * extent * ray.x,
             white.y + scale * extent * ray.y };
  }

private:
  static primary_xy
  chromaticity (double x, double y, double z)
  {
    // the ICC chromaticity readout clamps negative colorants before
    // normalization
    x = std::max (0., x);
    y = std::max (0., y);
    const auto sum = x + y + std::max (0., z);
    return { x / sum, y / sum };
  }
  static double
  cross (primary_xy a, primary_xy b)
  {
    return a.x * b.y - a.y * b.x;
  }
  std::array<primary_xy, 3> vertices;
  primary_xy white;
};

inline cmsVEC3
primary_xyz (primary_xy value)
{
  constexpr auto epsilon = std::numeric_limits<float>::epsilon ();
  const auto y = std::copysign (
      std::max (std::abs (value.y), double (epsilon)), value.y);
  return { { value.x / y, 1, (1 - value.x - y) / y } };
}

inline cmsMAT3
primary_inverse (const cmsMAT3 &matrix)
{
  // matrices.c:23-35 leaves a zero inverse for a degenerate triangle.
  // LittleCMS rejects some narrow but valid gamuts at maximum attenuation
  cmsMAT3 cofactors;
  for (int i = 0; i < 3; ++i)
    _cmsVEC3cross (&cofactors.v[i], &matrix.v[(i + 1) % 3],
                   &matrix.v[(i + 2) % 3]);
  const double determinant = _cmsVEC3dot (&matrix.v[0], &cofactors.v[0]);
  if (std::abs (determinant) < 1e-7)
    return {};
  cmsMAT3 result;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      result.v[i].n[j] = cofactors.v[j].n[i] / determinant;
  return result;
}

inline cmsMAT3
primary_matrix (const std::array<primary_xy, 3> &rgb, primary_xy white)
{
  cmsMAT3 basis;
  for (std::size_t i = 0; i < rgb.size (); ++i)
    {
      const auto xyz = primary_xyz (rgb[i]);
      for (int j = 0; j < 3; ++j)
        basis.v[j].n[i] = xyz.n[j];
    }
  const auto gains = applied (primary_inverse (basis), primary_xyz (white));
  return product (basis, diagonal (gains));
}
}
