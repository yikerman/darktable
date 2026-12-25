/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "common/catalog_source.h"
#include "common/catalog_schema/locations.h"
#include "common/catalog_schema/sql.h"

#include <algorithm>
#include <utility>

namespace dt
{
namespace fs = std::filesystem;

std::optional<version_info> find_version(catalog_store &store, version_id id)
{
  statement row(store, "SELECT source,head FROM versions WHERE id=? AND removed=0", id.value);
  if(!row.step()) return {};
  version_info result{id, {}, {}};
  std::ranges::copy(row.blob(0), result.source.bytes.begin());
  if(!row.is_null(1)) result.head = revision_id{row.integer(1)};
  return result;
}

static bool _regular(const fs::path &path)
{
  std::error_code ec;
  return fs::is_regular_file(path, ec);
}

std::vector<source_location> source_locations(catalog_store &store, source_id source)
{
  std::vector<source_location> locations;
  statement rows(store, "SELECT path,offline FROM locations WHERE source=? ORDER BY offline,path",
                 source.bytes);
  while(rows.step()) locations.push_back({rows.text(0), rows.integer(1) != 0});
  return locations;
}

std::variant<resolved_source, source_error> resolve_source(catalog_store &store, source_id source)
{
  // release the read transaction before opening potentially slow originals
  const auto locations = source_locations(store, source);
  auto failure = source_error::unavailable;
  for(const auto &[path, offline] : locations)
  {
    if(!_regular(path)) continue;
    auto found = resolve_source(source, path);
    if(auto *file = std::get_if<resolved_source>(&found))
      return resolved_source{std::move(file->source), offline};
    if(std::get<source_error>(found) == source_error::changed) failure = source_error::changed;
  }
  statement embedded(store, "SELECT payload FROM embedded_originals JOIN assets ON assets.id=source"
                            " WHERE source=?", source.bytes);
  if(embedded.step())
  {
    pinned_source copy(embedded.blob(0));
    if(copy.id() != source) throw catalog_error(SQLITE_CORRUPT, "damaged embedded original");
    return resolved_source{std::move(copy), true};
  }
  return failure;
}

fs::path catalog_detail::location(const fs::path &path)
{
  if(!path.has_filename() || path.native().find('\0') != std::string::npos)
    throw std::invalid_argument("invalid original path");
  // keep the final name even if it is a symlink or no longer exists
  return fs::weakly_canonical(fs::absolute(path).parent_path()) / path.filename();
}

bool catalog_detail::reserved(catalog_write &tx, const fs::path &path)
{
  return statement(tx, "SELECT 1 FROM file_intents WHERE old_path=?1 OR new_path=?1"
                       " OR ?1 GLOB '*/.darktable-' || token || '/original'", path.native()).step();
}

catalog_change catalog_detail::affected(catalog_write &tx, source_id source)
{
  catalog_change change;
  statement rows(tx, "SELECT id FROM versions WHERE source=? AND removed=0 ORDER BY id", source.bytes);
  while(rows.step()) change.versions.push_back(version_id{rows.integer(0)});
  return change;
}

version_id import_source(catalog_store &store, edit_events &events, const fs::path &path)
{
  const auto location = catalog_detail::location(path);
  const auto file = _regular(location) ? pinned_source::read(location) : std::nullopt;
  if(!file) throw std::invalid_argument("original unavailable");
  catalog_write tx(store);
  catalog_change change;
  const auto result = catalog_detail::bind_source(tx, file->id(), location, change);
  tx.commit();
  if(!change.versions.empty()) events.publish(std::move(change));
  return result;
}

version_id catalog_detail::bind_source(catalog_write &tx, source_id source,
                                       const fs::path &location, catalog_change &notice)
{
  if(catalog_detail::reserved(tx, location)) throw std::invalid_argument("pending file operation");
  statement(tx, "INSERT INTO sources(id) VALUES(?) ON CONFLICT DO NOTHING", source.bytes).run();
  const auto added = statement(tx, "INSERT INTO locations(path,source) VALUES(?,?)"
                                   " ON CONFLICT(path) DO NOTHING", location.native(), source.bytes).run();
  if(!added && !statement(tx, "SELECT 1 FROM locations WHERE path=? AND source=?",
                          location.native(), source.bytes).step())
    throw std::invalid_argument("original path belongs to different content");

  auto change = catalog_detail::affected(tx, source);
  const bool create = change.versions.empty();
  if(create)
  {
    statement insert(tx, "INSERT INTO versions(source) VALUES(?) RETURNING id", source.bytes);
    insert.step();
    change.versions.push_back(version_id{insert.integer(0)});
  }
  if(create || added)
    notice.versions.insert(notice.versions.end(), change.versions.begin(), change.versions.end());
  return change.versions.front();
}

version_id duplicate_version(catalog_store &store, edit_events &events, version_id id, bool copy_edit)
{
  catalog_write tx(store);
  version_id copy;
  {
    statement insert(tx, "INSERT INTO versions(source,head,rating,rejected)"
                         " SELECT source,CASE WHEN ? THEN head END,rating,rejected FROM versions"
                         " WHERE id=? AND removed=0 RETURNING id", int(copy_edit), id.value);
    if(!insert.step()) throw std::invalid_argument("missing version");
    copy = version_id{insert.integer(0)};
  }
  statement(tx, "INSERT INTO version_labels(version,label)"
                " SELECT ?,label FROM version_labels WHERE version=?", copy.value, id.value).run();
  statement(tx, "INSERT INTO version_tags(version,tag)"
                " SELECT ?,tag FROM version_tags WHERE version=?", copy.value, id.value).run();
  statement(tx, "INSERT INTO version_metadata(version,key,value)"
                " SELECT ?,key,value FROM version_metadata WHERE version=?", copy.value, id.value).run();
  tx.commit();
  events.publish(catalog_change{{copy}});
  return copy;
}

bool remove_version(catalog_store &store, edit_events &events, version_id id)
{
  catalog_write tx(store);
  if(!statement(tx, "UPDATE versions SET removed=1 WHERE id=? AND removed=0", id.value).run()) return false;
  tx.commit();
  events.publish(catalog_change{{id}});
  return true;
}

bool relink_source(catalog_store &store, edit_events &events, source_id source,
                   const fs::path &old_path, const fs::path &new_path)
{
  const auto destination = catalog_detail::location(new_path);
  if(!_regular(destination) || std::holds_alternative<source_error>(resolve_source(source, destination)))
    return false;

  catalog_write tx(store);
  if(catalog_detail::reserved(tx, destination)
     || statement(tx, "SELECT 1 FROM locations WHERE path=?", destination.native()).step()) return false;
  if(old_path.empty())
  {
    if(!statement(tx, "INSERT INTO locations(path,source) SELECT ?,id FROM sources WHERE id=?"
                      " AND NOT EXISTS(SELECT 1 FROM locations WHERE source=sources.id AND offline=0)",
                  destination.native(), source.bytes).run()) return false;
  }
  else
  {
    const auto previous = catalog_detail::location(old_path);
    if(catalog_detail::reserved(tx, previous)
       || !statement(tx, "UPDATE locations SET path=? WHERE source=? AND path=? AND offline=0",
                     destination.native(), source.bytes, previous.native()).run()) return false;
  }
  auto change = catalog_detail::affected(tx, source);
  tx.commit();
  events.publish(std::move(change));
  return true;
}
}
