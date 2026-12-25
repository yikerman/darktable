/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/geotagging.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::geo
{
namespace
{
point
_between (point a, point b, double t)
{
  // interpolate on the unit sphere, including across the antimeridian
  constexpr double radians = std::numbers::pi / 180;
  const auto unit = [=] (point p)
    {
      const double lat = p.latitude * radians, lon = p.longitude * radians;
      return std::array{ std::cos (lat) * std::cos (lon),
                         std::cos (lat) * std::sin (lon), std::sin (lat) };
    };
  const auto u = unit (a), v = unit (b);
  const double angle = std::acos (
      std::clamp (u[0] * v[0] + u[1] * v[1] + u[2] * v[2], -1., 1.));
  if (angle >= std::numbers::pi - 1e-9)
    throw std::invalid_argument ("ambiguous antipodal track segment");
  const double s
      = angle < 1e-7 ? 1 - t : std::sin ((1 - t) * angle) / std::sin (angle);
  const double r = angle < 1e-7 ? t : std::sin (t * angle) / std::sin (angle);
  const double x = s * u[0] + r * v[0], y = s * u[1] + r * v[1],
               z = s * u[2] + r * v[2];
  point p{ std::atan2 (z, std::hypot (x, y)) / radians,
           std::atan2 (y, x) / radians };
  if (a.elevation && b.elevation)
    p.elevation = std::lerp (*a.elevation, *b.elevation, t);
  return p;
}
}

std::optional<point>
interpolate (std::span<const segment> track, timestamp time)
{
  for (const auto &part : track)
    {
      const auto &samples = part.samples;
      if (!part.enabled || samples.empty () || time < samples.front ().time
          || time > samples.back ().time)
        continue;
      const auto it = std::ranges::lower_bound (samples, time, {}, &fix::time);
      if (it->time == time)
        return it->gps;
      const auto &a = *(it - 1);
      return _between (a.gps, it->gps,
                       double ((time - a.time).count ())
                           / (it->time - a.time).count ());
    }
  return {};
}

edits
match (std::span<const segment> track, const photographs &photos,
       std::span<const version_id> targets, std::string_view camera_zone,
       std::chrono::microseconds offset)
{
  edits changes;
  for (const auto id : targets)
    {
      const auto &before = photos.at (id);
      if (before.capture_time.empty ())
        continue;
      if (auto p = interpolate (
              track, parse_time (before.capture_time, camera_zone) + offset))
        changes[id] = { before, { *p, before.capture_time } };
    }
  return changes;
}
}
