/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/masks/brush.h"

#include <algorithm>
#include <array>
#include <span>

namespace dt::masks
{
float
brush::effective_radius () const
{
  // the size control spans 100%, but the brush covers at most the short side
  return std::min (float (radius), .5f);
}

void
brush::adjust (bool change_hardness, bool increase)
{
  const auto factor = increase ? 1 / .97 : .97;
  if (change_hardness)
    hardness = std::clamp (hardness * factor, .0005, 1.);
  else
    radius = std::clamp (radius * factor, .00005, .5);
}

mask_knot
brush::sample (mask_point point, float strength) const
{
  mask_knot k{ point, effective_radius (), float (hardness) };
  switch (pressure)
    {
    case pressure_mode::off:
      break;
    case pressure_mode::hardness_relative:
      k.hardness = std::max (.0005f, k.hardness * strength);
      break;
    case pressure_mode::hardness_absolute:
      k.hardness = std::max (.0005f, strength);
      break;
    case pressure_mode::opacity_relative:
    case pressure_mode::opacity_absolute:
      // density starts at one, independent of the shape's opacity
      k.density = std::max (.05f, strength);
      break;
    case pressure_mode::size_relative:
      k.radius = std::max (.00005f, k.radius * strength);
      break;
    }
  return k;
}

void
smooth (stroke &s, std::size_t i)
{
  auto &k = s.knots[i];
  const auto n = s.knots.size ();
  const auto a = i == 0 && !s.closed ? i : (i + n - 1) % n;
  const auto b = i + 1 == n && !s.closed ? i : (i + 1) % n;
  // reflecting the neighbor at an open end doubles its tangent
  const auto prev = s.knots[a].point, next = s.knots[b].point;
  const float divisor = a == i || b == i ? 3 : 6;
  const float x = (next.x - prev.x) / divisor, y = (next.y - prev.y) / divisor;
  k.in = { k.point.x - x, k.point.y - y };
  k.out = { k.point.x + x, k.point.y + y };
}

// measure brush changes at the projection onto the centerline, so even
// a perfectly straight stroke can retain a change in pressure
static float
_error (const mask_knot &a, const mask_knot &b, const mask_knot &k)
{
  const float dx = b.point.x - a.point.x, dy = b.point.y - a.point.y;
  const float length2 = dx * dx + dy * dy;
  const float dot
      = dx * (k.point.x - a.point.x) + dy * (k.point.y - a.point.y);
  const float t = length2 == 0 ? 0 : std::clamp (dot / length2, 0.f, 1.f);
  const auto error = [t] (float start, float end, float sample)
    {
      const float d = sample - (start + t * (end - start));
      return d * d;
    };
  return error (a.point.x, b.point.x, k.point.x)
         + error (a.point.y, b.point.y, k.point.y)
         + error (a.radius, b.radius, k.radius)
         + .01f
               * (error (a.hardness, b.hardness, k.hardness)
                  + error (a.density, b.density, k.density));
}

stroke
brush::finish (const stroke &samples) const
{
  if (samples.knots.size () == 1)
    return samples;
  constexpr std::array factors{ .0025f, .01f, .04f };
  const float limit = factors[std::size_t (smoothing)] * effective_radius ()
                      * effective_radius ();
  stroke result{ .knots = { samples.knots.front () },
                 .linear_falloff = samples.linear_falloff };
  // the Ramer-Douglas-Peucker split can be as deep as the input
  std::vector<std::span<const mask_knot>> pending{ samples.knots };
  while (!pending.empty ())
    {
      const auto part = pending.back ();
      pending.pop_back ();
      std::size_t split = 0;
      float largest = 0;
      for (std::size_t i = 1; i + 1 < part.size (); ++i)
        if (const float e = _error (part.front (), part.back (), part[i]);
            e > largest)
          {
            split = i;
            largest = e;
          }
      if (largest >= limit)
        {
          pending.push_back (part.subspan (split));
          pending.push_back (part.first (split + 1));
        }
      else
        result.knots.push_back (part.back ());
    }
  for (std::size_t i = 0; i < result.knots.size (); ++i)
    smooth (result, i);
  return result;
}
}
