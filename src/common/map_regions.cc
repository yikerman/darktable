/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/map_regions.h"
#include "common/catalog_schema/sql.h"
#include "control/work_queue.h"

#include <cmath>

namespace dt::geo
{
namespace
{
constexpr std::string_view prefix = "darktable|locations|";

// a version may deliberately clear the GPS inherited from its original.
// an empty string suppresses the source value, an absent key inherits it
constexpr char query[] =
  "SELECT v.id,coalesce(g.value,sg.value,''),coalesce(t.value,st.value,'')"
  " FROM versions v"
  " LEFT JOIN version_metadata g ON g.version=v.id AND g.key='gps'"
  " LEFT JOIN source_metadata sg ON sg.source=v.source AND sg.key='gps'"
  " LEFT JOIN version_metadata t ON t.version=v.id AND t.key='capture_time'"
  " LEFT JOIN source_metadata st ON st.source=v.source AND st.key='capture_time'"
  " WHERE v.removed=0";

observation _photo(statement &row)
{
  observation result;
  const auto gps = row.text(1);
  if(!gps.empty()) result.gps = parse_point(gps);
  result.capture_time = row.text(2);
  return result;
}

observation _read(catalog_write &tx, version_id id)
{
  static const auto single = std::string(query) + " AND v.id=?";
  statement row(tx, single.c_str(), id.value);
  if(!row.step()) throw std::invalid_argument("photograph is no longer available");
  return _photo(row);
}

std::string _vertices(const region &area)
{
  const auto &v = area.vertices;
  if(area.kind == shape::polygon)
  {
    if(v.size() < 3) throw std::invalid_argument("location needs at least three points");
    const auto east = [&](point p) { return std::remainder(p.longitude - v.front().longitude, 360.); };
    double twice_area = 0;
    auto a = v.back();
    for(const auto b : v)
    {
      twice_area += east(a) * (b.latitude - v.front().latitude) - east(b) * (a.latitude - v.front().latitude);
      a = b;
    }
    if(twice_area == 0) throw std::invalid_argument("location boundary has no area");
  }
  else if(v.size() != 2 || v[0].latitude == v[1].latitude
          || std::remainder(v[0].longitude - v[1].longitude, 360.) == 0)
    throw std::invalid_argument("invalid location boundary");
  std::string result;
  for(const auto p : v)
  {
    if(!result.empty()) result.push_back(' ');
    result += encode(p);
  }
  return result;
}

std::vector<saved_region> _regions(auto &db)
{
  statement rows(db, "SELECT tag,name,shape,vertices FROM map_regions JOIN tags ON tags.id=tag ORDER BY name");
  std::vector<saved_region> result;
  while(rows.step())
  {
    const auto name = rows.text(1);
    if(!name.starts_with(prefix)) throw std::invalid_argument("invalid location tag");
    region area{name.substr(prefix.size()), shape(rows.integer(2)), {}};
    const auto text = rows.text(3);
    std::string_view s(text);
    while(!s.empty())
    {
      const auto n = s.find(' ');
      area.vertices.push_back(parse_point(s.substr(0, n)));
      if(n == s.npos) break;
      s.remove_prefix(n + 1);
    }
    _vertices(area);
    result.push_back({rows.integer(0), std::move(area)});
  }
  return result;
}

void _require(catalog_write &tx, const saved_region &area)
{
  if(!statement(tx, "SELECT 1 FROM map_regions JOIN tags ON id=tag"
                    " WHERE tag=? AND name=? AND shape=? AND vertices=?",
                area.tag, tag_name(area.value), int(area.value.kind), _vertices(area.value)).step())
    throw std::invalid_argument("location has changed");
}

void _collect(catalog_write &tx, std::int64_t tag, std::set<version_id> &versions)
{
  statement rows(tx, "SELECT version FROM version_tags WHERE tag=?", tag);
  while(rows.step()) versions.insert(version_id{rows.integer(0)});
}

void _replace_tags(catalog_write &tx, version_id id, const observation &photo, const std::vector<saved_region> &areas)
{
  for(const auto &area : areas)
    if(photo.gps && contains(area.value, *photo.gps))
      statement(tx, "INSERT OR IGNORE INTO version_tags(version,tag) VALUES(?,?)", id.value, area.tag).run();
    else
      statement(tx, "DELETE FROM version_tags WHERE version=? AND tag=?", id.value, area.tag).run();
}
}

std::string tag_name(const region &area)
{
  if(area.name.empty() || area.name.find('\0') != area.name.npos || area.name.front() == '|'
     || area.name.back() == '|' || area.name.find("||") != area.name.npos)
    throw std::invalid_argument("invalid location name");
  return std::string(prefix) + area.name;
}

photographs read_photos(catalog_store &store)
{
  statement rows(store, query);
  photographs result;
  while(rows.step()) result.emplace(version_id{rows.integer(0)}, _photo(rows));
  return result;
}

std::vector<saved_region> regions(catalog_store &store)
{
  return _regions(store);
}

saved_region save_region(catalog_store &store, edit_events &events, region area,
                          const std::optional<saved_region> &previous)
{
  const auto name = tag_name(area), vertices = _vertices(area);
  catalog_write tx(store);
  std::int64_t tag;
  std::set<version_id> changed;
  if(previous)
  {
    _require(tx, *previous);
    tag = previous->tag;
    _collect(tx, tag, changed);
    statement(tx, "UPDATE tags SET name=? WHERE id=?", name, tag).run();
    statement(tx, "UPDATE map_regions SET shape=?,vertices=? WHERE tag=?", int(area.kind), vertices, tag).run();
    statement(tx, "DELETE FROM version_tags WHERE tag=?", tag).run();
  }
  else
  {
    statement insert(tx, "INSERT INTO tags(name) VALUES(?) RETURNING id", name);
    insert.step();
    tag = insert.integer(0);
    statement(tx, "INSERT INTO map_regions(tag,shape,vertices) VALUES(?,?,?)", tag, int(area.kind), vertices).run();
  }
  for(const auto &[id, photo] : read_photos(store))
    if(photo.gps && contains(area, *photo.gps))
    {
      statement(tx, "INSERT INTO version_tags(version,tag) VALUES(?,?)", id.value, tag).run();
      changed.insert(id);
    }
  tx.commit();
  events.publish(catalog_change{{changed.begin(), changed.end()}});
  return {tag, std::move(area)};
}

void delete_region(catalog_store &store, edit_events &events, const saved_region &area)
{
  catalog_write tx(store);
  _require(tx, area);
  std::set<version_id> changed;
  _collect(tx, area.tag, changed);
  statement(tx, "DELETE FROM version_tags WHERE tag=?", area.tag).run();
  statement(tx, "DELETE FROM tags WHERE id=?", area.tag).run();
  tx.commit();
  events.publish(catalog_change{{changed.begin(), changed.end()}});
}

facts_change apply(catalog_store &store, edit_events &events, const edits &changes, std::stop_token stop)
{
  check_canceled(stop);
  catalog_write tx(store);
  const auto areas = _regions(tx);
  facts_change result;
  catalog_change notice;
  for(const auto &[id, delta] : changes)
  {
    check_canceled(stop);
    if(_read(tx, id) != delta.before) throw std::invalid_argument("photo location or time changed");
    facts_patch patch;
    if(delta.before.gps != delta.after.gps)
    {
      const auto &p = delta.after.gps;
      patch.metadata["gps"] = p ? encode(*p) : std::string{};
      for(const auto &area : areas)
        patch.tags[tag_name(area.value)] = p && contains(area.value, *p);
    }
    if(delta.before.capture_time != delta.after.capture_time)
      patch.metadata["capture_time"] = delta.after.capture_time;
    catalog_detail::change_version(tx, id, patch, result);
    if(result.versions.contains(id)) notice.versions.push_back(id);
  }
  check_canceled(stop);
  tx.commit();
  if(!notice.versions.empty()) events.publish(std::move(notice));
  return result;
}

void index_import(catalog_write &tx, version_id id)
{
  const auto areas = _regions(tx);
  if(!areas.empty()) _replace_tags(tx, id, _read(tx, id), areas);
}
}
