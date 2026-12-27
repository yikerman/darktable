/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/masks/path.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace dt::masks
{
static double
_signed_area (const outline &curve)
{
  double sum = 0;
  auto p = curve.back ();
  for (auto q : curve)
    {
      sum += std::imag (std::conj (p) * q);
      p = q;
    }
  return .5 * sum;
}

namespace
{
using point = std::complex<double>;

point
_unit (point v)
{
  return std::abs (v) > 1e-12 ? v / std::abs (v) : point{};
}

double
_dot (point a, point b)
{
  return std::real (std::conj (a) * b);
}

struct ring
{
  const outline &points;
  int n = int (points.size ());
  point
  operator[] (int k) const
  {
    return points[(k % n + n) % n];
  }

  point
  tangent (int k, int side) const
  {
    const auto back = (*this)[k] - (*this)[k - 2],
               forward = (*this)[k + 2] - (*this)[k];
    if (_dot (_unit (back), _unit (forward)) < .82)
      return _unit (side > 0 ? forward : back);
    return _unit (back + forward);
  }
  double
  bend (int k) const
  {
    return std::arg (((*this)[k + 3] - (*this)[k])
                     * std::conj ((*this)[k] - (*this)[k - 3]));
  }
  int
  corner (int a, int b) const
  {
    if (b - a < 14)
      return 0;
    double peak = 0;
    for (int i = a + 3; i <= b - 3; ++i)
      peak = std::max (peak, std::abs (bend (i)));
    if (peak < .004)
      return 0;
    double best = .3 * peak;
    int split = 0;
    for (int i = a + 6; i <= b - 6; ++i)
      {
        const auto jump = std::abs (bend (i + 3) - bend (i - 3));
        if (jump > best)
          {
            best = jump;
            split = i;
          }
      }
    return split;
  }
};

struct cubic
{
  point p, a, b, q;
  point
  at (double t) const
  {
    const auto u = 1 - t;
    return u * u * u * p + 3 * u * u * t * a + 3 * u * t * t * b
           + t * t * t * q;
  }
};

struct span_fit
{
  cubic curve;
  double error;
  int split;
};

// solve the two tangent lengths by least squares. project the samples back
// onto the fit at each pass (develop/masks/path.c:2774-2868)
span_fit
_fit (const ring &r, int first, int last, point t0, point t1)
{
  const auto p = r[first], q = r[last];
  cubic c{ p, p, q, q };
  const auto chord = std::abs (q - p);
  std::vector<double> parameters (last - first + 1);
  for (int i = first + 1; i <= last; ++i)
    parameters[i - first]
        = parameters[i - first - 1] + std::abs (r[i] - r[i - 1]);
  const auto length = parameters.back ();
  if (length > 0)
    for (auto &t : parameters)
      t /= length;
  for (int pass = 0; pass < 4; ++pass)
    {
      double aa = 0, ab = 0, bb = 0, ad = 0, bd = 0;
      for (int i = first + 1; i < last; ++i)
        {
          const auto t = parameters[i - first], u = 1 - t;
          const auto a = 3 * u * u * t * t0, b = -3 * u * t * t * t1;
          const auto delta = r[i] - (u * u * u + 3 * u * u * t) * p
                             - (t * t * t + 3 * u * t * t) * q;
          aa += std::norm (a);
          ab += _dot (a, b);
          bb += std::norm (b);
          ad += _dot (a, delta);
          bd += _dot (b, delta);
        }
      const auto det = aa * bb - ab * ab;
      double left = chord / 3, right = left;
      if (det > 1e-12)
        {
          const auto x = (ad * bb - ab * bd) / det,
                     y = (aa * bd - ad * ab) / det;
          if (x > .001 * chord && y > .001 * chord)
            {
              left = std::min (x, chord);
              right = std::min (y, chord);
            }
        }
      c.a = p + left * t0;
      c.b = q - right * t1;
      for (int i = first + 1; i < last; ++i)
        {
          auto &t = parameters[i - first];
          const auto u = 1 - t;
          const auto delta = c.at (t) - r[i];
          const auto d = 3.
                         * (u * u * (c.a - p) + 2 * t * u * (c.b - c.a)
                            + t * t * (q - c.b));
          const auto dd
              = 6. * (u * (c.b - 2. * c.a + p) + t * (q - 2. * c.b + c.a));
          const auto denom = std::norm (d) + _dot (delta, dd);
          if (std::abs (denom) > 1e-12)
            t = std::clamp (t - _dot (delta, d) / denom,
                            parameters[i - first - 1], 1.);
        }
    }
  // the sample parameter is an estimate. use the distance to the fitted
  // curve itself to decide whether to introduce a node
  std::array<point, 33> samples;
  for (std::size_t i = 0; i < samples.size (); ++i)
    samples[i] = c.at (double (i) / (samples.size () - 1));
  span_fit fit{ c, 0, (first + last) / 2 };
  for (int i = first + 1; i < last; ++i)
    {
      double best = INFINITY;
      for (std::size_t j = 1; j < samples.size (); ++j)
        {
          const auto v = samples[j] - samples[j - 1],
                     delta = r[i] - samples[j - 1];
          const auto t = std::clamp (
              _dot (delta, v) / std::max (1e-20, std::norm (v)), 0., 1.);
          best = std::min (best, std::norm (delta - t * v));
        }
      if (best > fit.error)
        {
          fit.error = best;
          fit.split = i;
        }
    }
  fit.error = std::sqrt (fit.error);
  return fit;
}

void
_append (std::vector<cubic> &spans, const ring &r, int a, int b,
         double tolerance, int depth)
{
  const auto left = r.tangent (a, 1), right = r.tangent (b, -1);
  auto fit = _fit (r, a, b, left, right);
  if (fit.error > tolerance)
    {
      const auto chord = _unit (r[b] - r[a]);
      if (_dot (chord, left) > .9986 && _dot (chord, right) > .9986)
        {
          const auto flat = _fit (r, a, b, chord, chord);
          if (flat.error <= tolerance)
            fit = flat;
        }
    }
  if (fit.error <= tolerance || b - a < 8)
    {
      spans.push_back (fit.curve);
      return;
    }
  const int turn = depth >= 8 ? (a + b) / 2 : r.corner (a, b);
  const int k = turn ? turn : std::clamp (fit.split, a + 2, b - 2);
  _append (spans, r, a, k, tolerance, depth + 1);
  _append (spans, r, k, b, tolerance, depth + 1);
}

// a concavity can disappear while shrinking. take the longest forward
// subsequence of projected anchors on one unwrapped lap
std::vector<int>
_ordered (const std::vector<int> &land, int period)
{
  std::vector<std::int64_t> pos;
  std::vector<int> tail, prev;
  for (int i = 0; i < int (land.size ()); ++i)
    {
      int d = i ? land[i] - land[i - 1] : 0;
      if (d > period / 2)
        d -= period;
      if (d < -period / 2)
        d += period;
      pos.push_back (i ? pos.back () + d : 0);
      const auto it = std::ranges::lower_bound (
          tail, pos.back (), {}, [&] (int k) { return pos[k]; });
      prev.push_back (it == tail.begin () ? -1 : *(it - 1));
      if (it == tail.end ())
        tail.push_back (i);
      else
        *it = i;
    }
  std::vector<int> keep;
  for (int i = tail.back (); i >= 0; i = prev[i])
    keep.push_back (i);
  std::ranges::reverse (keep);
  const int start = keep.front ();
  std::vector<int> out;
  for (int i : keep)
    {
      auto k = pos[i] - pos[start] + land[start];
      if (out.empty ()
          || (k > out.back () + 1 && k < out.front () + period - 2))
        out.push_back (int (k));
    }
  if (out.size () < 3)
    out = { 0, period / 4, period / 2, 3 * period / 4 };
  return out;
}
}

stroke
fit_outline (outline points, const stroke &anchors, pixel_rect bounds,
             double offset, double tolerance)
{
  const auto map = [&] (mask_point p)
    {
      return point{ double (p.x) * bounds.width,
                    double (p.y) * bounds.height };
    };
  outline knots;
  for (const auto &k : anchors.knots)
    knots.push_back (map (k.point));
  const auto area = _signed_area (knots);
  if (area * _signed_area (points) < 0)
    std::ranges::reverse (points);
  const ring curve{ points }, base{ knots };
  std::vector<int> land;
  for (int i = 0; i < base.n; ++i)
    {
      const auto &k = anchors.knots[i];
      point tangent
          = map (k.out.value_or (k.point)) - map (k.in.value_or (k.point));
      if (std::abs (tangent) < 1e-9)
        tangent = base[i + 1] - base[i - 1];
      const auto target
          = base[i]
            + point{ 0., area >= 0 ? -offset : offset } * _unit (tangent);
      const auto near = std::ranges::min_element (
          points, {}, [&] (auto v) { return std::norm (v - target); });
      land.push_back (near - points.begin ());
    }
  auto keep = _ordered (land, curve.n);
  keep.push_back (keep.front () + curve.n);
  std::vector<cubic> spans;
  for (std::size_t i = 1; i < keep.size (); ++i)
    _append (spans, curve, keep[i - 1], keep[i], tolerance, 0);
  const auto normalized = [&] (point p)
    {
      return mask_point{ float (p.real () / bounds.width),
                         float (p.imag () / bounds.height) };
    };
  stroke result{ {}, true };
  point in = spans.back ().b;
  for (const auto &curve : spans)
    {
      mask_knot k{ normalized (curve.p), 0 };
      k.in = normalized (in);
      k.out = normalized (curve.a);
      result.knots.push_back (k);
      in = curve.b;
    }
  return result;
}
}
