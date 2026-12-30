/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/map_settings.hpp"
#include "core/contract.hpp"
#include "session/location.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <tuple>

namespace dt::geo
{
namespace
{
constexpr double pi = std::numbers::pi;

constexpr double latitude_limit
    = 85.0511287798066; // atan(sinh(pi)), the square Web Mercator grid

double
_north (double latitude)
{
  return std::asinh (
             std::tan (std::clamp (latitude, -latitude_limit, latitude_limit)
                       * pi / 180))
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

// two degrees north and east as in views/map.c:1026, before pixel rounding
double
_ratio (double latitude)
{
  const double south
      = std::clamp (latitude, -latitude_limit, latitude_limit - 2);
  return 180 * (_north (south + 2) - _north (south));
}

std::optional<region>
_boundary (region area, point center, double dx, double dy)
{
  // a wider interval would be decoded as its complement
  if (std::abs (dx) > 90 || std::abs (center.latitude) + std::abs (dy) > 90)
    return {};
  area.vertices = {
    { center.latitude - dy, std::remainder (center.longitude - dx, 360.) },
    { center.latitude + dy, std::remainder (center.longitude + dx, 360.) }
  };
  const auto &a = area.vertices.front (), &b = area.vertices.back ();
  if (a.latitude == b.latitude
      || std::remainder (b.longitude - a.longitude, 360.) * dx <= 0)
    return {};
  return area;
}

struct bounds
{
  point center;
  double dx, dy;
};

bounds
_bounds (const region &area)
{
  pre (area.kind != shape::polygon);
  const auto &a = area.vertices.front (), &b = area.vertices.back ();
  const double dx = .5 * std::remainder (b.longitude - a.longitude, 360.);
  return { { (a.latitude + b.latitude) * .5,
             std::remainder (a.longitude + dx, 360.) },
           dx,
           (b.latitude - a.latitude) * .5 };
}
}

std::vector<std::size_t>
region_counts (std::span<const saved_region> areas, const photographs &photos)
{
  if (areas.empty ())
    return {};
  std::vector<const point *> points;
  points.reserve (photos.size ());
  for (const auto &[id, photo] : photos)
    if (photo.gps)
      points.push_back (&*photo.gps);
  // latitude has a single closed interval even across the date line
  std::ranges::sort (points, {}, &point::latitude);
  std::vector<std::size_t> counts;
  counts.reserve (areas.size ());
  for (const auto &area : areas)
    {
      const auto [south, north] = std::ranges::minmax_element (
          area.value.vertices, {}, &point::latitude);
      const auto first = std::ranges::lower_bound (points, south->latitude, {},
                                                   &point::latitude);
      const auto last = std::ranges::upper_bound (points, north->latitude, {},
                                                  &point::latitude);
      counts.push_back (
          std::ranges::count_if (first, last, [&] (const point *p)
                                   { return contains (area.value, *p); }));
    }
  return counts;
}

std::optional<region>
viewport::new_region (shape kind) const
{
  pre (kind != shape::polygon);
  const auto pixel = 360. / _world (zoom);
  const auto ratio = _ratio (center.latitude);
  // at minimum zoom a thumbnail can span half the globe or cross a pole
  const auto radius = std::min ({ marker_size * pixel, 90 - pixel,
                                  (90 - std::abs (center.latitude)) * ratio });
  return _boundary ({ {}, kind, {} }, center, radius, radius / ratio);
}

std::optional<region>
move_region (region area, point center)
{
  const auto [from, dx, dy] = _bounds (area);
  return _boundary (std::move (area), center, dx,
                    dy * _ratio (from.latitude) / _ratio (center.latitude));
}

std::optional<region>
resize_region (region area, double width, double height)
{
  pre (width > 0 && height > 0);
  const auto [center, dx, dy] = _bounds (area);
  return _boundary (std::move (area), center, dx * width, dy * height);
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
  zoom = std::clamp (zoom + steps, 1., 19.);
  const double world = _world (zoom);
  center = {
    _latitude (_north (pinned.latitude) + (anchor.y - height * .5) / world),
    std::remainder (pinned.longitude - (anchor.x - width * .5) * 360 / world,
                    360.)
  };
}

static void
_frame (viewport &view, double bottom, double top, double left, double span,
        double maximum)
{
  view.center
      = { (bottom + top) * .5, std::remainder (left + span * .5, 360.) };
  const double x = view.width / std::max (span / 360., 1e-9);
  const double y
      = view.height / std::max (_north (top) - _north (bottom), 1e-9);
  view.zoom = std::clamp (std::floor (std::log2 (std::min (x, y) / 256.)), 1.,
                          maximum);
}

void
viewport::locate (point position, const search_frame &frame)
{
  if (const auto &b = frame.bounds)
    {
      // an ordered longitude interval may span more than half the world
      const auto span = b->east - b->west;
      _frame (*this, b->south, b->north, b->west, span < 0 ? span + 360 : span,
              19);
      return;
    }
  center = position;
  // village maps to residential, unknown types keep the zero-initialized
  // village zoom (libs/location.c:242-259,484,659-674)
  const auto &type = frame.type;
  if (type == "village" || type == "residential" || type == "residental")
    zoom = 18;
  else if (type == "administrative")
    zoom = 17;
  else if (type == "city" || type == "hamlet")
    zoom = 8;
  else
    zoom = 12;
}

void
viewport::fit (std::span<const point> positions, bool frame_markers)
{
  if (positions.empty ())
    return;
  std::vector<double> east;
  double top = -90, bottom = 90;
  for (const auto &p : positions)
    {
      east.push_back (p.longitude);
      top = std::max (top, p.latitude);
      bottom = std::min (bottom, p.latitude);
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
  // the pin is at the bottom left of the picture (views/map.c:3055)
  const double margin = frame_markers ? .01 : 0.;
  left -= margin * .2;
  const double span = 360 - gap + 1.2 * margin;
  top = std::min (top + margin, 90.);
  bottom = std::max (bottom - margin * .2, -90.);
  _frame (*this, bottom, top, left, span, 16);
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

namespace
{
struct member
{
  version_id id;
  point gps;
};
struct bin
{
  std::vector<member> members{};
  std::size_t label = 0;
};
using cell = std::pair<int, int>;
using bins = std::map<cell, bin>;

// the density test sees eight neighbors. expansion into adjacent longitude
// columns stops at the current latitude (views/map.c:3427-3457,3481-3512)
void
_expand (bins &grid, cell seed, std::size_t label, int remaining)
{
  const auto [x, y] = seed;
  if (auto here = grid.find (seed); here != grid.end ())
    here->second.label = label;
  if (!remaining)
    return;
  for (const cell &next : { cell{ x - 1, y - 1 },
                            { x - 1, y },
                            { x, y - 1 },
                            { x, y + 1 },
                            { x + 1, y - 1 },
                            { x + 1, y } })
    if (auto neighbor = grid.find (next);
        neighbor != grid.end () && !neighbor->second.label)
      _expand (grid, next, label, remaining - 1);
}

void
_cluster (bins &grid, std::size_t minimum)
{
  // one fewer than the setting, excluding the pivot (views/map.c:3524)
  const auto threshold = minimum - 1;
  std::size_t label = 0;
  std::set<int> columns;
  for (const auto &[key, b] : grid)
    {
      columns.insert (key.first);
      if (b.members.size () >= threshold)
        _expand (grid, key, ++label, 250);
    }

  // an empty pivot in a populated column can also bind its neighbors
  std::set<cell> candidates;
  for (const auto &[key, b] : grid)
    for (int x = key.first - 1; x <= key.first + 1; ++x)
      if (columns.contains (x))
        for (int y = key.second - 1; y <= key.second + 1; ++y)
          candidates.emplace (x, y);
  for (const auto &[x, y] : candidates)
    {
      std::size_t count = 0;
      for (int i = x - 1; i <= x + 1; ++i)
        for (int j = y - 1; j <= y + 1; ++j)
          if (auto b = grid.find ({ i, j });
              b != grid.end () && (!b->second.label || (x == i && y == j)))
            count += b->second.members.size ();
      if (count >= threshold)
        _expand (grid, { x, y }, ++label, 250);
    }
  // bounded continuation past a long chain (views/map.c:3561-3576)
  for (int pass = 0; pass < 20; ++pass)
    {
      const auto assigned
          = [] (const auto &entry) { return entry.second.label != 0; };
      const auto before = std::ranges::count_if (grid, assigned);
      if (!before || std::size_t (before) == grid.size ())
        break;
      for (const auto &[key, b] : grid)
        if (b.label)
          _expand (grid, key, b.label, 1);
      if (before == std::ranges::count_if (grid, assigned))
        break;
    }
  std::map<std::size_t, bin *> leaders;
  for (auto &[key, b] : grid)
    if (b.label)
      {
        const auto [it, first] = leaders.try_emplace (b.label, &b);
        if (!first)
          {
            it->second->members.append_range (b.members);
            b.members.clear ();
          }
      }
}
}

std::vector<marker>
viewport::markers (const photographs &photos, const edits &preview,
                   const browse_session *filter, int factor,
                   std::size_t minimum, std::size_t limit) const
{
  if (factor <= 0 || !minimum)
    throw std::invalid_argument ("invalid marker grouping");
  // angular bins anchored at (0,0) do not change membership as the map pans
  // views/map.c:1520-1531,3351-3376,3523
  const double km_per_pixel = (156412000 >> int (zoom)) * 1e-6;
  const double side = .66 * marker_size * km_per_pixel * factor / 100;
  const double step = side / 6371 * 180 / pi;
  bins grid;
  for (const auto &[id, photo] : photos)
    {
      if (filter && !filter->position (id))
        continue;
      const auto it = preview.find (id);
      const auto &gps
          = it == preview.end () ? photo.gps : it->second.after.gps;
      if (!gps)
        continue;
      const auto xy = project (*gps);
      if (xy.x < 0 || xy.y < 0 || xy.x >= width || xy.y >= height)
        continue;
      grid[{ int (std::floor (gps->longitude / step)),
             int (std::floor (gps->latitude / step)) }]
          .members.push_back ({ id, *gps });
    }
  // at thresholds of one every occupied bin is itself a new core
  if (minimum > 2)
    _cluster (grid, minimum);
  // the reference iterates images_latlong_index in descending latitude and
  // longitude, with the lower image id first on a tie (common/database.c:3517)
  const auto order = [] (const member &m)
    { return std::tuple{ -m.gps.latitude, -m.gps.longitude, m.id }; };
  std::vector<marker> result;
  for (auto &[key, b] : grid)
    {
      auto &group = b.members;
      if (group.empty ())
        continue;
      std::ranges::sort (group, {}, order);
      const auto &first = group.front ().gps;
      const auto &last = group.back ().gps;
      const bool same = first.latitude == last.latitude
                        && first.longitude == last.longitude;
      if (!same && !b.label && group.size () < minimum)
        {
          for (const auto &m : group)
            result.push_back ({ project (m.gps), { m.id } });
          continue;
        }
      point sum{};
      auto &entry = result.emplace_back ();
      entry.same_location = same;
      for (const auto &m : group)
        {
          entry.versions.push_back (m.id);
          sum.latitude += m.gps.latitude;
          sum.longitude += m.gps.longitude;
        }
      entry.position = project (
          { sum.latitude / group.size (), sum.longitude / group.size () });
    }
  // the northernmost image is drawn last on overlapping markers
  std::ranges::sort (result, {}, [] (const marker &m)
                       { return std::pair{ -m.position.y, m.position.x }; });
  if (result.size () > limit)
    result.resize (limit);
  return result;
}
}
