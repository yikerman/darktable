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

track_file::track_file (std::vector<segment> tracks)
    : segments (std::move (tracks))
{
  std::ranges::stable_sort (segments, {}, [] (const segment &s)
                              { return s.samples.front ().time; });
  for (const auto &s : segments)
    route.samples.append_range (s.samples);
  std::ranges::stable_sort (route.samples, {}, &fix::time);
}

static observation
_shift (observation photo, std::chrono::microseconds offset)
{
  auto &time = photo.capture_time;
  // a camera clock without a zone must stay local for subsequent GPX imports
  const bool local = time.find_first_of ("Zz+-", 19) == std::string::npos;
  time = shift_time (time, "UTC", offset);
  if (local)
    time.pop_back ();
  return photo;
}

edits
adjust_time (const photographs &photos, std::chrono::microseconds offset,
             std::string_view fixed)
{
  edits changes;
  for (const auto &[id, photo] : photos)
    if (!fixed.empty ())
      changes[id] = { photo, { photo.gps, std::string (fixed) } };
    else if (!photo.capture_time.empty () && offset.count ())
      changes[id] = { photo, _shift (photo, offset) };
  return changes;
}

assignments
track_file::match (const photographs &photos, std::string_view camera_zone,
                   std::chrono::microseconds offset) const
{
  assignments result;
  result.counts.resize (segments.size ());
  for (const auto &[id, photo] : photos)
    {
      if (photo.capture_time.empty ())
        continue;
      const auto time = parse_time (photo.capture_time, camera_zone) + offset;
      for (std::size_t i = 0; i < segments.size (); ++i)
        {
          const auto &s = segments[i];
          // the preceding segment owns the gap through the next start
          if (time < s.samples.front ().time)
            break;
          if (time > s.samples.back ().time
              && (i + 1 == segments.size ()
                  || time > segments[i + 1].samples.front ().time))
            continue;
          ++result.counts[i];
          if (s.enabled)
            {
              result.selected.push_back (id);
              auto before = photo;
              if (offset.count ())
                {
                  before = _shift (photo, offset);
                  result.times[id] = { photo, before };
                }
              // the first sample counts but has no preceding interval
              // (common/gpx.c:188-195)
              if (time > route.samples.front ().time)
                if (const auto gps = interpolate (std::span (&route, 1), time))
                  result.locations[id]
                      = { before, { *gps, before.capture_time } };
            }
          break;
        }
    }
  return result;
}
}
