/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/curve.h"
#include "core/contract.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace dt
{
namespace
{
using slopes = std::array<double, max_curve_points>;

slopes
_tangents (const curve_points &p, interpolation method)
{
  pre (valid_curve (p));
  const auto last = p.size () - 1;
  slopes h{}, delta{}, m{};
  for (std::size_t i = 0; i < last; ++i)
    {
      h[i] = p[i + 1].x - p[i].x;
      delta[i] = (p[i + 1].y - p[i].y) / h[i];
    }
  m[0] = delta[0];
  m[last] = delta[last - 1];
  switch (method)
    {
    case interpolation::linear:
      break;
    case interpolation::catmull_rom:
      for (std::size_t i = 1; i < last; ++i)
        m[i] = (p[i + 1].y - p[i - 1].y) / (h[i - 1] + h[i]);
      break;
    case interpolation::monotone_hermite:
      for (std::size_t i = 1; i < last; ++i)
        m[i] = (delta[i - 1] + delta[i]) / 2;
      for (std::size_t i = 0; i < last; ++i)
        {
          const double limit = 3 * std::abs (delta[i]);
          const double length = std::hypot (m[i], m[i + 1]);
          if (length > limit)
            {
              m[i] *= limit / length;
              m[i + 1] *= limit / length;
            }
        }
      break;
    case interpolation::cubic_spline:
      {
        // solve for matching second derivatives with natural ends
        slopes upper{};
        upper[0] = .5;
        m[0] *= 1.5;
        for (std::size_t i = 1; i < last; ++i)
          {
            const double pivot = 2 * (h[i] + h[i - 1]) - h[i] * upper[i - 1];
            upper[i] = h[i - 1] / pivot;
            m[i] = (3 * (h[i] * delta[i - 1] + h[i - 1] * delta[i])
                    - h[i] * m[i - 1])
                   / pivot;
          }
        m[last] = (3 * delta[last - 1] - m[last - 1]) / (2 - upper[last - 1]);
        for (auto i = last; i > 0; --i)
          m[i - 1] -= upper[i - 1] * m[i];
        break;
      }
    }
  return m;
}

double
_value (const curve_points &p, const slopes &m, std::size_t i, double x,
        interpolation method)
{
  const auto a = p[i], b = p[i + 1];
  const double h = b.x - a.x, t = (x - a.x) / h, u = 1 - t;
  if (method == interpolation::linear)
    return std::lerp (a.y, b.y, t);
  return (1 + 2 * t) * u * u * a.y + (1 + 2 * u) * t * t * b.y
         + h * t * u * (u * m[i] - t * m[i + 1]);
}
}

double
spline (const curve_points &points, interpolation method, double x)
{
  const auto m = _tangents (points, method);
  std::size_t i = 0;
  while (i + 2 < points.size () && x >= points[i + 1].x)
    ++i;
  return _value (points, m, i, x, method);
}

void
sample_curve (const curve_points &points, interpolation method,
              std::span<float> table)
{
  pre (table.size () > 1);
  const auto m = _tangents (points, method);
  const auto last = table.size () - 1;
  const auto start = std::size_t (points.front ().x * last);
  const auto end = std::size_t (points.back ().x * last);
  // CurveDataSample uses 16-bit codes even for the smaller graph table
  const auto constant
      = [] (double y) { return std::floor (y * 65535) / 65536; };
  std::fill_n (table.begin (), start, constant (points.front ().y));
  std::size_t i = 0;
  for (auto j = start; j <= end; ++j)
    {
      const double x = double (j) / last;
      while (i + 2 < points.size () && x >= points[i + 1].x)
        ++i;
      const double y = std::clamp (_value (points, m, i, x, method), 0., 1.);
      table[j] = float (std::round (y * 65535) / 65536);
    }
  std::fill (table.begin () + end + 1, table.end (),
             constant (points.back ().y));
}

std::array<float, 3>
curve_fit (std::span<const float> table, double endpoint, bool mirror)
{
  const double width = mirror ? 1 - endpoint : endpoint;
  pre (width > 0 && width <= 1 && !table.empty ());
  const auto sample = [&] (double fraction)
    {
      const double x = mirror ? 1 - fraction * width : fraction * width;
      return table[std::min (std::size_t (x * table.size ()),
                             table.size () - 1)];
    };
  const float y = sample (1);
  double exponent = 0;
  int count = 0;
  if (y != 0)
    for (const double t : { .7, .8, .9 })
      {
        const double ratio = sample (t) / double (y);
        if (ratio > 0)
          {
            exponent += std::log (ratio) / std::log (t);
            ++count;
          }
      }
  return { float (std::min (1 / width,
                            double (std::numeric_limits<float>::max ()))),
           y, count ? float (exponent / count) : 1.f };
}
}
