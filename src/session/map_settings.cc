/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/map_settings.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::geo
{
namespace
{
constexpr double pi = std::numbers::pi;

double
_north (double latitude)
{
  constexpr double limit
      = 85.0511287798066; // atan(sinh(pi)), the square Web Mercator grid
  return std::asinh (
             std::tan (std::clamp (latitude, -limit, limit) * pi / 180))
         / (2 * pi);
}

double
_latitude (double north)
{
  return std::atan (std::sinh (std::clamp (north, -.5, .5) * 2 * pi)) * 180
         / pi;
}

double
_world (double zoom)
{
  return 256 * std::exp2 (zoom);
}
}

screen_point
viewport::project (point p) const
{
  const double world = _world (zoom);
  return {
    width * .5
        + world * std::remainder (p.longitude - center.longitude, 360.) / 360,
    height * .5 + world * (_north (center.latitude) - _north (p.latitude))
  };
}

point
viewport::unproject (screen_point p) const
{
  const double world = _world (zoom);
  return { _latitude (_north (center.latitude) - (p.y - height * .5) / world),
           std::remainder (center.longitude + (p.x - width * .5) * 360 / world,
                           360.) };
}

void
viewport::pan (double dx, double dy)
{
  center = unproject ({ width * .5 - dx, height * .5 - dy });
}

void
viewport::zoom_at (screen_point anchor, double steps)
{
  const auto pinned = unproject (anchor);
  zoom = std::clamp (zoom + steps, 0., 20.);
  const double world = _world (zoom);
  center = {
    _latitude (_north (pinned.latitude) + (anchor.y - height * .5) / world),
    std::remainder (pinned.longitude - (anchor.x - width * .5) * 360 / world,
                    360.)
  };
}

void
viewport::fit (std::span<const point> positions)
{
  if (positions.empty ())
    return;
  std::vector<double> east;
  double top = -.5, bottom = .5;
  for (const auto &p : positions)
    {
      east.push_back (p.longitude);
      top = std::max (top, _north (p.latitude));
      bottom = std::min (bottom, _north (p.latitude));
    }
  // cut the longitude circle at the widest empty gap
  std::ranges::sort (east);
  double left = east.front (), gap = 360 + left - east.back ();
  for (std::size_t i = 1; i < east.size (); ++i)
    if (auto d = east[i] - east[i - 1]; d > gap)
      {
        left = east[i];
        gap = d;
      }
  const double span = 360 - gap;
  center = { _latitude ((bottom + top) * .5),
             std::remainder (left + span * .5, 360.) };
  const double x = std::max (1, width - 80) / std::max (span / 360., 1e-9);
  const double y = std::max (1, height - 80) / std::max (top - bottom, 1e-9);
  zoom = std::clamp (std::log2 (std::min (x, y) / 256.), 0., 16.);
}

std::vector<tile>
viewport::tiles () const
{
  const int z = int (zoom), count = 1 << z;
  const double world = _world (zoom), side = world / count;
  const double left = (.5 + center.longitude / 360) * world - width * .5;
  const double top = (.5 - _north (center.latitude)) * world - height * .5;
  std::vector<tile> result;
  for (int y = std::max (0, int (std::floor (top / side)));
       y < count && y * side < top + height; ++y)
    for (int x = int (std::floor (left / side)); x * side < left + width; ++x)
      result.push_back ({ { z, (x % count + count) % count, y },
                          { x * side - left, y * side - top },
                          side });
  return result;
}

std::vector<marker>
viewport::markers (const photographs &photos, const edits &preview,
                   const browse_session *filter, int spacing,
                   std::size_t minimum, std::size_t limit) const
{
  if (spacing <= 0 || !minimum)
    throw std::invalid_argument ("invalid marker grouping");
  std::map<std::pair<int, int>, marker> groups;
  const auto location = [&] (version_id id, const observation &photo)
    {
      const auto it = preview.find (id);
      return it == preview.end () ? photo.gps : it->second.after.gps;
    };
  for (const auto &[id, photo] : photos)
    {
      if (filter && !filter->position (id))
        continue;
      const auto gps = location (id, photo);
      if (!gps)
        continue;
      const auto xy = project (*gps);
      if (xy.x < 0 || xy.y < 0 || xy.x >= width || xy.y >= height)
        continue;
      auto &group = groups[{ int (xy.x) / spacing, int (xy.y) / spacing }];
      if (group.versions.empty ())
        group.position = xy;
      group.versions.push_back (id);
    }
  std::vector<marker> result;
  for (auto &[key, group] : groups)
    {
      if (result.size () == limit)
        break;
      if (group.versions.size () >= minimum)
        result.push_back (std::move (group));
      else
        for (auto id : group.versions)
          {
            if (result.size () == limit)
              break;
            result.push_back (
                { project (*location (id, photos.at (id))), { id } });
          }
    }
  return result;
}
}
