/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/curve.h"
#include "core/contract.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace dt
{
namespace
{
using slopes = std::array<double, max_curve_points>;

// solve the cyclic system of matching second derivatives. leave m[0] free
// until elimination has expressed the remaining tangents as a[i] + b[i] m[0]
slopes
_periodic_cubic (const slopes &h, const slopes &d, std::size_t last)
{
  slopes a{}, b{}, upper{};
  b[0] = 1;
  for (std::size_t i = 1; i <= last; ++i)
    {
      const double width = h[i - 1];
      const double pivot = 2 * (width + h[i]) - h[i] * upper[i - 1];
      upper[i] = width / pivot;
      a[i] = (3 * (h[i] * d[i - 1] + width * d[i]) - h[i] * a[i - 1]) / pivot;
      b[i] = -h[i] * b[i - 1] / pivot;
    }
  b[last] -= upper[last];
  for (auto i = last; i > 1; --i)
    {
      a[i - 1] -= upper[i - 1] * a[i];
      b[i - 1] -= upper[i - 1] * b[i];
    }
  a[0] = (3 * (h[0] * d[last] + h[last] * d[0]) - h[0] * a[last]
          - h[last] * a[1])
         / (2 * (h[0] + h[last]) + h[0] * b[last] + h[last] * b[1]);
  for (std::size_t i = 1; i <= last; ++i)
    a[i] += b[i] * a[0];
  return a;
}

slopes
_tangents (const curve_points &p, interpolation method,
           curve_sampling sampling)
{
  const bool periodic = sampling == curve_sampling::periodic;
  const auto last = p.size () - 1;
  slopes h{}, delta{}, m{};
  for (std::size_t i = 0; i < last; ++i)
    {
      h[i] = p[i + 1].x - p[i].x;
      delta[i] = (p[i + 1].y - p[i].y) / h[i];
    }
  m[0] = delta[0];
  m[last] = delta[last - 1];
  if (periodic)
    {
      h[last] = 1 - p.back ().x + p.front ().x;
      delta[last] = (p.front ().y - p.back ().y) / h[last];
    }
  switch (method)
    {
    case interpolation::linear:
      break;
    case interpolation::catmull_rom:
      if (periodic)
        {
          m[0] = (p[1].y - p[last].y) / (h[last] + h[0]);
          m[last] = (p[0].y - p[last - 1].y) / (h[last - 1] + h[last]);
        }
      for (std::size_t i = 1; i < last; ++i)
        m[i] = (p[i + 1].y - p[i - 1].y) / (h[i - 1] + h[i]);
      break;
    case interpolation::monotone_hermite:
      if (periodic)
        {
          // weighted harmonic mean, common/splines.cpp:375-383
          for (std::size_t i = 0; i <= last; ++i)
            {
              const auto prev = i ? i - 1 : last;
              const double a = delta[prev], b = delta[i];
              const double w = (h[prev] + 2 * h[i]) / (3 * (h[prev] + h[i]));
              m[i] = a * b > 0 ? a * b / (w * b + (1 - w) * a) : 0;
            }
          break;
        }
      for (std::size_t i = 1; i < last; ++i)
        m[i] = sampling == curve_sampling::bounded
                       && delta[i - 1] * delta[i] <= 0
                   ? 0
                   : (delta[i - 1] + delta[i]) / 2;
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
        if (periodic)
          return _periodic_cubic (h, delta, last);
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
  const auto next = i + 1 == p.size () ? 0 : i + 1;
  const auto a = p[i], b = p[next];
  // subtract first: adding a very small b.x to 1 can round to 1
  const double h = next ? b.x - a.x : (1 - a.x) + b.x;
  const double t = (x - a.x) / h, u = 1 - t;
  if (method == interpolation::linear)
    return std::lerp (a.y, b.y, t);
  return (1 + 2 * t) * u * u * a.y + (1 + 2 * u) * t * t * b.y
         + h * t * u * (u * m[i] - t * m[next]);
}
}

double
spline (const curve_points &points, interpolation method, double x,
        curve_sampling sampling)
{
  pre (valid_curve_points (points, 1));
  if (points.size () == 1)
    return points.front ().y;
  const bool periodic = sampling == curve_sampling::periodic;
  pre (!periodic || points.front ().x > 0 || points.back ().x < 1);
  const auto m = _tangents (points, method, sampling);
  if (periodic && (x < points.front ().x || x >= points.back ().x))
    return _value (points, m, points.size () - 1,
                   x < points.front ().x ? x + 1 : x, method);
  if (sampling == curve_sampling::bounded)
    x = std::clamp (x, points.front ().x, points.back ().x);
  std::size_t i = 0;
  while (i + 2 < points.size () && x >= points[i + 1].x)
    ++i;
  return _value (points, m, i, x, method);
}

void
sample_curve (const curve_points &points, interpolation method,
              std::span<float> table, curve_sampling sampling, double gain)
{
  pre (table.size () > 1
       && valid_curve_points (points,
                              sampling == curve_sampling::classic ? 2 : 1)
       && gain >= -1 && gain <= 3);
  const bool periodic = sampling == curve_sampling::periodic;
  pre (!periodic || points.front ().x > 0 || points.back ().x < 1);
  curve_points scaled;
  if (gain != 1)
    {
      scaled = points;
      for (auto &point : scaled)
        point.y = .5 + gain * (point.y - .5);
    }
  const auto &p = gain == 1 ? points : scaled;
  const auto last = table.size () - 1;
  const auto start = periodic ? 0 : std::size_t (p.front ().x * last);
  const auto end = periodic ? last : std::size_t (p.back ().x * last);
  // CurveDataSample stores the constant tails as truncated 16-bit codes
  const auto constant
      = [] (double y) { return std::uint16_t (int (y * 65535)) / 65536.f; };
  std::fill_n (table.begin (), start, constant (p.front ().y));
  std::fill (table.begin () + end + 1, table.end (), constant (p.back ().y));
  const auto code = [] (double y)
    { return float (std::round (std::clamp (y, 0., 1.) * 65535) / 65536); };
  if (sampling != curve_sampling::classic
      && std::ranges::all_of (p, [&] (knot point)
                                { return point.y == p.front ().y; }))
    {
      std::fill (table.begin () + start, table.begin () + end + 1,
                 code (p.front ().y));
      return;
    }
  const auto m = _tangents (p, method, sampling);
  std::size_t i = 0;
  for (auto j = start; j <= end; ++j)
    {
      const double x = double (j) / last;
      while (i + 1 < p.size () && x >= p[i + 1].x)
        ++i;
      double y;
      if (periodic && x < p.front ().x)
        y = _value (p, m, p.size () - 1, x + 1, method);
      else if (periodic)
        y = _value (p, m, i, x, method);
      else
        y = _value (p, m, std::min (i, p.size () - 2),
                    sampling == curve_sampling::classic
                        ? x
                        : std::max (x, p.front ().x),
                    method);
      table[j] = code (y);
    }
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
