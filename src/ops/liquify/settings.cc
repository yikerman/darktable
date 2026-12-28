/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"

#include <numbers>

namespace dt::ops
{
warp_node
mix_warps (const warp_node &a, const warp_node &b, warp_point position,
           float t)
{
  constexpr float pi = std::numbers::pi_v<float>;
  float from = std::arg (a.strength), to = std::arg (b.strength);
  if (from > 0 && to < -pi / 2)
    to += 2 * pi;
  else if (from < -pi / 2 && to > 0)
    from += 2 * pi;
  return { .segment = b.segment,
           .mode = a.mode,
           .point = position,
           .radius = std::lerp (std::abs (a.radius), std::abs (b.radius), t),
           .strength = std::polar (
               std::lerp (std::abs (a.strength), std::abs (b.strength), t),
               std::lerp (from, to, t)),
           .center = std::lerp (a.center, b.center, t),
           .feather = std::lerp (a.feather, b.feather, t) };
}

warp_point
curve_point (warp_point start, const warp_node &end, float t)
{
  const float u = 1 - t;
  return u * u * u * start + 3 * u * u * t * end.first
         + 3 * u * t * t * end.second + t * t * t * end.point;
}

void
warp_stamps (const liquify_settings &p,
             const std::function<void (const warp_node &, bool)> &emit)
{
  for (std::size_t i = 0; i < p.nodes.size (); ++i)
    {
      const auto &b = p.nodes[i];
      if (b.segment == warp_segment::start)
        {
          if (i + 1 == p.nodes.size ()
              || p.nodes[i + 1].segment == warp_segment::start)
            emit (b, false);
          continue;
        }
      const auto &a = p.nodes[i - 1];
      // sample the path by arc length, including the start of each segment
      // exactly once (iop/liquify.c:1720)
      std::array<warp_point, 100> points;
      const int count = b.segment == warp_segment::curve ? 100 : 2;
      points[0] = a.point;
      for (int j = 1; j < count - 1; ++j)
        points[j] = curve_point (a.point, b, j * .01f);
      points[count - 1] = b.point;
      double length = 0;
      for (int j = 1; j < count; ++j)
        length += std::abs (points[j] - points[j - 1]);
      double at = 0, begin = 0;
      for (int j = 1; j < count; ++j)
        {
          const auto delta = points[j] - points[j - 1];
          const double end = begin + std::abs (delta);
          while (at < end)
            {
              auto n = mix_warps (
                  a, b,
                  points[j - 1] + delta * float ((at - begin) / (end - begin)),
                  float (at / length));
              emit (n, true);
              at += .1 * std::abs (n.radius);
            }
          begin = end;
        }
    }
}

float
warp_stamp::weight (int index) const
{
  if (index == 0)
    return 1;
  if (index >= length ())
    return 0;
  // preserve the reference's upper-sample origin for interpolation of
  // the intensity table (iop/liquify.c:873-879)
  const double x = double (index) / length ();
  const auto sample = [&] (int i)
    {
      const double t = double (i) / (length () + 2), u = 1 - t;
      return std::pair{ 3 * t * u * (u * center + t * feather) + t * t * t,
                        u * u * (1 + 2 * t) };
    };
  int lo = 0, hi = length () + 1;
  while (hi - lo > 1)
    {
      const int mid = (lo + hi) / 2;
      (sample (mid).first < x ? lo : hi) = mid;
    }
  const auto [x0, y0] = sample (lo);
  const auto [x1, y1] = sample (hi);
  return float (y1 + (y1 - y0) * std::min (1., (x - x0) / (x1 - x0)));
}

std::vector<warp_stamp>
warp_map (const liquify_settings &p, input_area frame, output_area window)
{
  std::vector<warp_stamp> stamps;
  const float scale = std::max (frame.width, frame.height);
  warp_stamps (
      p,
      [&] (const warp_node &n, bool along)
        {
          const auto position = n.point * scale;
          const double x = double (frame.x) + std::round (position.real ()),
                       y = double (frame.y) + std::round (position.imag ());
          const double r = std::round (std::abs (n.radius) * scale);
          if (r == 0 || x + r < window.x || x - r >= window.x + window.width
              || y + r < window.y || y - r >= window.y + window.height)
            return;
          if (r > INT_MAX / warp_stamp::oversample - 1 || x < INT_MIN
              || x > INT_MAX || y < INT_MIN || y > INT_MAX)
            throw std::length_error ("unrepresentable liquify stamp");
          const auto strength = n.strength * (scale * (along ? .05f : .5f));
          const bool linear = n.mode == warp_mode::linear;
          const float radial = n.mode == warp_mode::grow ? -1.f : 1.f;
          stamps.push_back (
              { int (x), int (y), int (r), linear ? -strength : warp_point{},
                linear ? 0.f : radial * std::abs (strength) / float (r),
                n.center, n.feather });
        });
  return stamps;
}

static input_area
_needs (const liquify_settings &p, const operation_frame &frame,
        output_area window)
{
  const auto stamps = warp_map (p, frame.bounds, window);
  if (stamps.empty ())
    return next (window);
  double reach = 3;
  for (const auto &s : stamps)
    reach += std::abs (s.translation) + std::abs (s.radial) * s.radius;
  return around (window, std::int64_t (std::ceil (reach)), frame);
}

static operation_memory
_memory (const liquify_settings &p, const operation_frame &frame)
{
  const auto f = frame.bounds;
  const auto stamps = warp_map (p, f, tag<space::output> (f));
  if (stamps.empty ())
    return {};
  const std::size_t nx = (f.width + 63LL) / 64, ny = (f.height + 63LL) / 64;
  std::size_t words = nx * ny + 1;
  for (const auto &s : stamps)
    {
      const std::size_t axis = 2 * s.radius / 64 + 2;
      words += s.length () + 7 + std::min (nx, axis) * std::min (ny, axis);
    }
  return { .fixed_bytes = 2
                              * (words * sizeof (float)
                                 + stamps.size () * sizeof (warp_stamp))
                          + (nx * ny + 1) * sizeof (int),
           .managed_bytes_per_pixel = 4 * sizeof (float) };
}

namespace
{
using coordinate = std::complex<double>;

// interpolate displacements between the lattice points the kernel samples.
// a fold can have multiple preimages. start at the undistorted location
coordinate
_delta (const std::vector<warp_stamp> &stamps, coordinate q)
{
  const auto sample = [&] (double x, double y)
    {
      warp_point sum{};
      for (const auto &s : stamps)
        {
          const warp_point d{ float (x - s.x), float (y - s.y) };
          if (std::abs (d) < s.radius)
            sum += s.weight (int (
                       std::round (std::sqrt (std::norm (d)) * s.oversample)))
                   * (s.translation + s.radial * d);
        }
      return coordinate (sum);
    };
  const double x = std::floor (q.real ()), y = std::floor (q.imag ());
  const double u = q.real () - x, v = q.imag () - y;
  return (1 - v) * ((1 - u) * sample (x, y) + u * sample (x + 1, y))
         + v * ((1 - u) * sample (x, y + 1) + u * sample (x + 1, y + 1));
}

frame_change
_geometry (const liquify_settings &p, const operation_frame &frame)
{
  auto stamps = std::make_shared<const std::vector<warp_stamp>> (
      warp_map (p, frame.bounds, tag<space::output> (frame.bounds)));
  if (stamps->empty ())
    return unchanged (frame.bounds);
  const auto source
      = [stamps] (coordinate q) { return q + _delta (*stamps, q); };
  return {
    .bounds = tag<space::output> (frame.bounds),
    .forward
    = [source, stamps] (point_in<space::input> a) -> point_in<space::output>
      {
        const coordinate goal{ a.x, a.y };
        const auto solve = [&] (coordinate q)
          {
            for (int i = 0; i < 24; ++i)
              {
                const auto origin = source (q), error = origin - goal;
                if (std::norm (error) < 1e-14)
                  break;
                constexpr double h = 1e-4;
                const auto dx = (source (q + h) - origin) / h,
                           dy = (source (q + coordinate{ 0, h }) - origin) / h;
                const auto cross = [] (coordinate a, coordinate b)
                  { return std::imag (std::conj (a) * b); };
                const auto det = cross (dx, dy);
                auto step
                    = std::abs (det) < 1e-8
                          ? error
                          : coordinate{ cross (error, dy), cross (dx, error) }
                                / det;
                for (int k = 0;
                     std::norm (source (q - step) - goal) >= std::norm (error);
                     ++k)
                  {
                    if (k == 8)
                      return q;
                    step *= .5;
                  }
                q -= step;
              }
            return q;
          };
        auto q = solve (goal);
        if (std::norm (source (q) - goal) > 1e-12)
          {
            const auto center
                = [] (const warp_stamp &s) { return coordinate (s.x, s.y); };
            const auto closest = std::ranges::min_element (
                *stamps, {},
                [&] (const auto &s) { return std::norm (goal - center (s)); });
            const auto other = solve (center (*closest));
            if (std::norm (source (other) - goal)
                < std::norm (source (q) - goal))
              q = other;
          }
        return { q.real (), q.imag () };
      },
    .reverse = [source] (point_in<space::output> a) -> point_in<space::input>
      {
        const auto p = source ({ a.x, a.y });
        return { p.real (), p.imag () };
      }
  };
}

using n = warp_node;
member_of<n>
_pair (warp_point n::*member)
{
  return { member, [] (warp_point z)
             { return std::vector<float>{ z.real (), z.imag () }; },
           [] (const std::vector<float> &values, warp_point &z)
             {
               if (values.size () != 2)
                 return false;
               z = { values[0], values[1] };
               return std::abs (z) <= 8.f;
             } };
}

std::vector<field<n>>
_fields ()
{
  return { { .key = "segment",
             .value = &n::segment,
             .label = N_ ("segment"),
             .choices = { N_ ("point"), N_ ("line"), N_ ("curve") } },
           { .key = "mode",
             .value = &n::mode,
             .label = N_ ("warp"),
             .choices
             = { N_ ("linear"), N_ ("radial grow"), N_ ("radial shrink") } },
           { .key = "joint",
             .value = &n::joint,
             .label = N_ ("node"),
             .choices = { N_ ("cusp"), N_ ("smooth"), N_ ("symmetrical"),
                          N_ ("autosmooth") } },
           { "point", _pair (&n::point), N_ ("position") },
           { "radius", _pair (&n::radius), N_ ("radius") },
           { "strength", _pair (&n::strength), N_ ("strength") },
           { "first", _pair (&n::first), N_ ("first control") },
           { "second", _pair (&n::second), N_ ("second control") },
           { "center", &n::center, N_ ("hardness (center)") },
           { "feather", &n::feather, N_ ("hardness (feather)") } };
}
}
using s = liquify_settings;
extern const operation_spec liquify_spec = operation_definition<s>{
  .label = N_ ("liquify"),
  .model = color_model::rgb,
  .fields = { { .key = "nodes",
                .value = { &s::nodes, _fields () },
                .label = N_ ("nodes") } },
  .needs = _needs,
  .memory = _memory,
  .geometry = _geometry,
  .blend_geometry = true,
  .valid =
      [] (const s &p)
    {
      return p.nodes.size () <= s::limit
             && (p.nodes.empty ()
                 || p.nodes.front ().segment == warp_segment::start)
             && std::ranges::all_of (
                 p.nodes, [] (const warp_node &node)
                   { return std::abs (node.radius) >= 1.f / 65536; });
    },
  .order = 18
};
}
