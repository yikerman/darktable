/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/map_regions.h"
#include "catalog/catalog_schema/sql.h"
#include "core/work_queue.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <ranges>

namespace dt::geo
{
namespace
{
constexpr char query[] = "SELECT v.id,(SELECT value FROM photo_metadata WHERE "
                         "version=v.id AND key='gps'),"
                         " (SELECT value FROM photo_metadata WHERE "
                         "version=v.id AND key='capture_time')"
                         " FROM versions v WHERE v.removed=0";

observation
_photo (statement &row)
{
  observation result;
  const auto gps = row.text (1);
  if (!gps.empty ())
    result.gps = parse_point (gps);
  result.capture_time = row.text (2);
  return result;
}

observation
_read (catalog_write &tx, version_id id)
{
  static const auto single = std::string (query) + " AND v.id=?";
  statement row (tx, single.c_str (), id.value);
  if (!row.step ())
    throw std::invalid_argument ("photograph is no longer available");
  return _photo (row);
}

std::string
_vertices (const region &area)
{
  const auto &v = area.vertices;
  if (area.kind == shape::polygon)
    {
      if (v.size () < 3)
        throw std::invalid_argument ("location needs at least three points");
      const auto east = [&] (point p)
        { return std::remainder (p.longitude - v.front ().longitude, 360.); };
      double twice_area = 0;
      auto a = v.back ();
      for (const auto b : v)
        {
          twice_area += east (a) * (b.latitude - v.front ().latitude)
                        - east (b) * (a.latitude - v.front ().latitude);
          a = b;
        }
      if (twice_area == 0)
        throw std::invalid_argument ("location boundary has no area");
    }
  else if (v.size () != 2 || v[0].latitude == v[1].latitude
           || std::remainder (v[0].longitude - v[1].longitude, 360.) == 0)
    throw std::invalid_argument ("invalid location boundary");
  std::string result;
  for (const auto p : v)
    {
      if (!result.empty ())
        result.push_back (' ');
      result += encode (p);
    }
  return result;
}

std::vector<saved_region>
_regions (auto &db)
{
  statement rows (
      db, "SELECT id,name,shape,vertices FROM map_regions ORDER BY name");
  std::vector<saved_region> result;
  while (rows.step ())
    {
      auto area = decode_region (rows.text (1), shape (rows.integer (2)),
                                 rows.text (3));
      result.push_back ({ rows.integer (0), std::move (area) });
    }
  return result;
}

void
_require (catalog_write &tx, const saved_region &area)
{
  if (!statement (tx,
                  "SELECT 1 FROM map_regions WHERE id=? AND name=? AND "
                  "shape=? AND vertices=?",
                  area.id, area.value.name, int (area.value.kind),
                  _vertices (area.value))
           .step ())
    throw std::invalid_argument ("location has changed");
}

void
_check_name (const std::string &name)
{
  if (name.empty () || name.find ('\0') != name.npos || name.front () == '|'
      || name.back () == '|' || name.find ("||") != name.npos)
    throw std::invalid_argument ("invalid location name");
}
}

region
decode_region (std::string name, shape kind, std::string_view s)
{
  region area{ std::move (name), kind, {} };

  while (!s.empty ())
    {
      const auto n = s.find (' ');
      area.vertices.push_back (parse_point (s.substr (0, n)));
      if (n == s.npos)
        break;
      s.remove_prefix (n + 1);
    }
  _vertices (area);
  return area;
}

static photographs
_photos (statement &rows)
{
  photographs result;
  while (rows.step ())
    result.emplace (version_id{ rows.integer (0) }, _photo (rows));
  return result;
}

photographs
read_photos (catalog_store &store)
{
  statement rows (store, query);
  return _photos (rows);
}

photographs
read_photos (catalog_store &store, std::span<const version_id> ids)
{
  static const auto selected
      = std::string (query) + " AND v.id IN (SELECT value FROM json_each(?))";
  statement rows (
      store, selected.c_str (),
      std::format ("{}", ids | std::views::transform (&version_id::value)));
  auto result = _photos (rows);
  for (auto id : ids)
    if (!result.contains (id))
      throw std::invalid_argument ("photograph is no longer available");
  return result;
}

std::vector<saved_region>
regions (catalog_store &store)
{
  return _regions (store);
}

std::vector<version_id>
photos_within (catalog_store &store, std::int64_t id)
{
  const auto areas = _regions (store);
  const auto area = std::ranges::find (areas, id, &saved_region::id);
  std::vector<version_id> versions;
  if (area != areas.end ())
    for (const auto &[version, photo] : read_photos (store))
      if (photo.gps && contains (area->value, *photo.gps))
        versions.push_back (version);
  return versions;
}

saved_region
save_region (catalog_store &store, edit_events &events, region area,
             const std::optional<saved_region> &previous)
{
  _check_name (area.name);
  const auto vertices = _vertices (area);
  catalog_write tx (store);
  std::int64_t id;
  if (previous)
    {
      _require (tx, *previous);
      id = previous->id;
      statement (tx,
                 "UPDATE map_regions SET name=?,shape=?,vertices=? WHERE id=?",
                 area.name, int (area.kind), vertices, id)
          .run ();
    }
  else
    {
      statement insert (tx,
                        "INSERT INTO map_regions(name,shape,vertices) "
                        "VALUES(?,?,?) RETURNING id",
                        area.name, int (area.kind), vertices);
      insert.step ();
      id = insert.integer (0);
    }
  tx.commit ();
  events.publish (catalog_change{});
  return { id, std::move (area) };
}

void
delete_region (catalog_store &store, edit_events &events,
               const saved_region &area)
{
  catalog_write tx (store);
  _require (tx, area);
  statement (tx, "DELETE FROM map_regions WHERE id=?", area.id).run ();
  tx.commit ();
  events.publish (catalog_change{});
}

bool
restore_region (catalog_store &store, edit_events &events,
                const region_change &change, bool forward)
{
  const auto &was = forward ? change.before : change.after;
  const auto &next = forward ? change.after : change.before;
  catalog_write tx (store);
  if (was
      && !statement (tx,
                     "DELETE FROM map_regions WHERE id=? AND name=? AND "
                     "shape=? AND vertices=?",
                     change.id, was->name, int (was->kind), _vertices (*was))
              .run ())
    return false;
  if (next)
    {
      _check_name (next->name);
      if (!statement (tx,
                      "INSERT INTO map_regions(id,name,shape,vertices) "
                      "VALUES(?,?,?,?)"
                      " ON CONFLICT DO NOTHING",
                      change.id, next->name, int (next->kind),
                      _vertices (*next))
               .run ())
        return false;
    }
  tx.commit ();
  events.publish (catalog_change{});
  return true;
}

facts_change
apply (catalog_store &store, edit_events &events, const edits &changes,
       std::stop_token stop)
{
  check_canceled (stop);
  catalog_write tx (store);
  facts_change result;
  for (const auto &[id, delta] : changes)
    {
      check_canceled (stop);
      if (_read (tx, id) != delta.before)
        throw std::invalid_argument ("photo location or time changed");
      facts_patch patch;
      if (delta.before.gps != delta.after.gps)
        patch.metadata["gps"]
            = delta.after.gps ? encode (*delta.after.gps) : std::string{};
      if (delta.before.capture_time != delta.after.capture_time)
        patch.metadata["capture_time"] = delta.after.capture_time;
      catalog_detail::change_version (tx, id, patch, result);
    }
  check_canceled (stop);
  catalog_detail::publish (tx, events, result);
  return result;
}
}
