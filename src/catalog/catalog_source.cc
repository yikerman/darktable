/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_source.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"

#include <algorithm>
#include <utility>

namespace dt
{
namespace fs = std::filesystem;

std::optional<catalog_detail::version_record>
catalog_detail::read_version (catalog_store &store, version_id id)
{
  statement row (
      store,
      "SELECT source,head,initial FROM versions WHERE id=? AND removed=0",
      id.value);
  if (!row.step ())
    return {};
  version_record result{ { id, {}, {} } };
  std::ranges::copy (row.blob (0), result.version.source.bytes.begin ());
  if (!row.is_null (1))
    result.version.head = revision_id{ row.integer (1) };
  if (!row.is_null (2))
    result.initial = revision_id{ row.integer (2) };
  return result;
}

std::optional<version_info>
find_version (catalog_store &store, version_id id)
{
  return catalog_detail::read_version (store, id).transform (
      [] (const auto &record) { return record.version; });
}

void
catalog_detail::restore_initial (catalog_write &tx, version_id id,
                                 std::optional<revision_id> initial)
{
  statement (tx, "UPDATE versions SET initial=nullif(?,0) WHERE id=?",
             initial.value_or (revision_id{}).value, id.value)
      .run ();
}

static std::vector<version_id>
_versions (auto &db, source_id source)
{
  std::vector<version_id> versions;
  statement rows (
      db, "SELECT id FROM versions WHERE source=? AND removed=0 ORDER BY id",
      source.bytes);
  while (rows.step ())
    versions.push_back (version_id{ rows.integer (0) });
  return versions;
}

std::vector<version_id>
source_versions (catalog_store &store, source_id source)
{
  return _versions (store, source);
}

std::optional<fs::path>
version_location (catalog_store &store, version_id version)
{
  statement row (store,
                 "SELECT location FROM versions WHERE id=? AND removed=0",
                 version.value);
  if (!row.step ())
    throw std::invalid_argument ("missing version");
  if (row.is_null (0))
    return {};
  return row.text (0);
}

std::vector<version_id>
location_versions (catalog_store &store, const fs::path &path,
                   bool include_removed)
{
  statement rows (store,
                  "SELECT id FROM versions WHERE location=? AND (removed=0 OR "
                  "?) ORDER BY id",
                  path.native (), int (include_removed));
  std::vector<version_id> ids;
  while (rows.step ())
    ids.push_back ({ rows.integer (0) });
  return ids;
}

static bool
_regular (const fs::path &path)
{
  std::error_code ec;
  return fs::is_regular_file (path, ec);
}

std::vector<source_location>
source_locations (catalog_store &store, source_id source)
{
  std::vector<source_location> locations;
  statement rows (store,
                  "SELECT path,offline FROM locations WHERE source=? ORDER BY "
                  "offline,path",
                  source.bytes);
  while (rows.step ())
    locations.push_back ({ rows.text (0), rows.integer (1) != 0 });
  return locations;
}

std::variant<resolved_source, source_error>
resolve_source (catalog_store &store, source_id source)
{
  // release the read transaction before opening potentially slow originals
  const auto locations = source_locations (store, source);
  auto failure = source_error::unavailable;
  for (const auto &[path, offline] : locations)
    {
      if (!_regular (path))
        continue;
      auto found = resolve_source (source, path);
      if (auto *file = std::get_if<resolved_source> (&found))
        return resolved_source{ std::move (file->source), offline };
      if (std::get<source_error> (found) == source_error::changed)
        failure = source_error::changed;
    }
  statement embedded (
      store,
      "SELECT payload FROM embedded_originals JOIN assets ON assets.id=source"
      " WHERE source=?",
      source.bytes);
  if (embedded.step ())
    {
      pinned_source copy (embedded.blob (0));
      if (copy.id () != source)
        throw catalog_error (SQLITE_CORRUPT, "damaged embedded original");
      return resolved_source{ std::move (copy), true };
    }
  return failure;
}

std::vector<missing_original>
missing_originals (catalog_store &store)
{
  std::vector<source_id> sources;
  {
    statement rows (store,
                    "SELECT DISTINCT source FROM versions WHERE removed=0"
                    " EXCEPT SELECT source FROM embedded_originals");
    while (rows.step ())
      std::ranges::copy (rows.blob (0),
                         sources.emplace_back ().bytes.begin ());
  }
  std::vector<missing_original> missing;
  for (const auto &source : sources)
    {
      const auto locations = source_locations (store, source);
      if (std::ranges::any_of (locations, _regular, &source_location::path))
        continue;
      const auto path
          = locations.empty () ? fs::path{} : locations.front ().path;
      std::error_code ec;
      missing.push_back (
          { source, path, fs::is_directory (path.parent_path (), ec) });
    }
  return missing;
}

fs::path
catalog_detail::location (const fs::path &path)
{
  if (!path.has_filename () || path.native ().find ('\0') != std::string::npos)
    throw std::invalid_argument ("invalid original path");
  // keep the final name even if it is a symlink or no longer exists
  return fs::weakly_canonical (fs::absolute (path).parent_path ())
         / path.filename ();
}

static bool
_reserved (auto &tx, const fs::path &path)
{
  return statement (
             tx,
             "SELECT 1 FROM file_intents WHERE old_path=?1 OR new_path=?1"
             " OR ?1 GLOB '*/.darktable-' || token || '/original'",
             path.native ())
      .step ();
}

bool
catalog_detail::reserved (catalog_write &tx, const fs::path &path)
{
  return _reserved (tx, path);
}

bool
can_import_at (catalog_store &store, const fs::path &path, source_id source)
{
  return !_reserved (store, path)
         && !statement (store,
                        "SELECT 1 FROM locations WHERE path=? AND (offline OR "
                        "(source<>? AND EXISTS "
                        "(SELECT 1 FROM versions WHERE "
                        "location=locations.path AND removed=0)))",
                        path.native (), source.bytes)
                 .step ();
}

catalog_change
catalog_detail::affected (catalog_write &tx, source_id source)
{
  return { _versions (tx, source) };
}

// another primary with the same content has independent versions
static void
_vacate (catalog_write &tx, const fs::path &path, source_id source)
{
  statement (
      tx,
      "DELETE FROM locations WHERE path=? AND source<>? AND offline=0 AND NOT "
      "EXISTS"
      " (SELECT 1 FROM versions WHERE location=locations.path AND removed=0)",
      path.native (), source.bytes)
      .run ();
}

version_id
import_source (catalog_store &store, edit_events &events, const fs::path &path)
{
  const auto location = catalog_detail::location (path);
  const auto file
      = _regular (location) ? pinned_source::read (location) : std::nullopt;
  if (!file)
    throw std::invalid_argument ("original unavailable");
  catalog_write tx (store);
  catalog_change change;
  const auto result
      = catalog_detail::bind_source (tx, file->id (), location, change);
  tx.commit ();
  if (!change.versions.empty ())
    events.publish (std::move (change));
  return result;
}

version_id
catalog_detail::bind_source (catalog_write &tx, source_id source,
                             const fs::path &location, catalog_change &notice)
{
  if (catalog_detail::reserved (tx, location))
    throw std::invalid_argument ("pending file operation");
  _vacate (tx, location, source);
  statement (tx, "INSERT INTO sources(id) VALUES(?) ON CONFLICT DO NOTHING",
             source.bytes)
      .run ();
  const auto added
      = statement (tx,
                   "INSERT INTO locations(path,source) VALUES(?,?)"
                   " ON CONFLICT(path) DO NOTHING",
                   location.native (), source.bytes)
            .run ();
  if (!added
      && !statement (tx,
                     "SELECT 1 FROM locations WHERE path=? AND source=? AND "
                     "offline=0",
                     location.native (), source.bytes)
              .step ())
    throw std::invalid_argument ("original path belongs to different content");

  const auto rebound
      = statement (tx,
                   "UPDATE versions SET location=? WHERE source=? AND "
                   "location IS NULL AND removed=0",
                   location.native (), source.bytes)
            .run ();
  version_id version{};
  {
    statement bound (tx,
                     "SELECT id FROM versions WHERE removed=0 AND location=? "
                     "ORDER BY id LIMIT 1",
                     location.native ());
    if (bound.step ())
      version = { bound.integer (0) };
  }
  if (!version.value)
    {
      statement insert (
          tx, "INSERT INTO versions(source,location) VALUES(?,?) RETURNING id",
          source.bytes, location.native ());
      insert.step ();
      version = { insert.integer (0) };
      notice.versions.push_back (version);
    }
  else if (added || rebound)
    notice.versions.append_range (
        catalog_detail::affected (tx, source).versions);
  return version;
}

std::string
catalog_detail::order_key (std::string_view previous, std::string_view next)
{
  // digits are 0 to f. g ends the key of an imported photograph, and a key
  // never ends in 0 because nothing would fit below it
  static constexpr std::string_view digits = "0123456789abcdefg";
  std::string key;
  bool bounded = true;
  for (std::size_t i = 0;; ++i)
    {
      const auto low = i < previous.size () ? digits.find (previous[i]) : 0;
      const auto high = bounded ? digits.find (next.at (i)) : 16;
      if (high > low + 1)
        return key + digits[(low + high) / 2];
      key += digits[low];
      bounded = bounded && low == high;
    }
}

version_id
catalog_detail::duplicate (catalog_write &tx, version_id id, bool copy_edit)
{
  std::string key;
  {
    statement place (
        tx,
        "SELECT sequence,coalesce((SELECT min(sequence) FROM versions"
        " WHERE sequence>v.sequence),sequence||'g') FROM versions v WHERE "
        "id=? AND removed=0",
        id.value);
    if (!place.step ())
      throw std::invalid_argument ("missing version");
    key = order_key (place.text (0), place.text (1));
  }
  version_id copy;
  {
    statement insert (
        tx,
        "INSERT INTO "
        "versions(source,head,initial,rating,rejected,photo_group,position,"
        " imported,changed,location)"
        " SELECT source,CASE WHEN ?1 THEN head ELSE initial "
        "END,initial,rating,rejected,"
        " photo_group,?2,imported,CASE WHEN ?1 THEN changed END,location"
        " FROM versions WHERE id=?3 RETURNING id",
        int (copy_edit), key, id.value);
    insert.step ();
    copy = version_id{ insert.integer (0) };
  }
  statement (tx,
             "INSERT INTO version_labels(version,label)"
             " SELECT ?,label FROM version_labels WHERE version=?",
             copy.value, id.value)
      .run ();
  statement (tx,
             "INSERT INTO version_tags(version,tag)"
             " SELECT ?,tag FROM version_tags WHERE version=?",
             copy.value, id.value)
      .run ();
  statement (tx,
             "INSERT INTO version_metadata(version,key,value)"
             " SELECT ?,key,value FROM version_metadata WHERE version=?",
             copy.value, id.value)
      .run ();
  return copy;
}

version_id
duplicate_version (catalog_store &store, edit_events &events, version_id id,
                   bool copy_edit)
{
  catalog_write tx (store);
  const auto copy = catalog_detail::duplicate (tx, id, copy_edit);
  tx.commit ();
  events.publish (catalog_change{ { copy } });
  return copy;
}

bool
catalog_detail::remove (catalog_write &tx, version_id id)
{
  return statement (
             tx,
             "UPDATE versions SET removed=1,photo_group=NULL,position=NULL"
             " WHERE id=? AND removed=0",
             id.value)
             .run ()
         != 0;
}

bool
remove_version (catalog_store &store, edit_events &events, version_id id)
{
  catalog_write tx (store);
  if (!catalog_detail::remove (tx, id))
    return false;
  tx.commit ();
  events.publish (catalog_change{ { id } });
  return true;
}

bool
relink_source (catalog_store &store, edit_events &events, source_id source,
               const fs::path &old_path, const fs::path &new_path)
{
  const auto destination = catalog_detail::location (new_path);
  if (!_regular (destination)
      || std::holds_alternative<source_error> (
          resolve_source (source, destination)))
    return false;

  catalog_write tx (store);
  _vacate (tx, destination, source);
  if (catalog_detail::reserved (tx, destination)
      || statement (tx, "SELECT 1 FROM locations WHERE path=?",
                    destination.native ())
             .step ())
    return false;
  if (old_path.empty ())
    {
      if (!statement (tx,
                      "INSERT INTO locations(path,source) SELECT ?,id FROM "
                      "sources WHERE id=?"
                      " AND NOT EXISTS(SELECT 1 FROM locations WHERE "
                      "source=sources.id AND offline=0)",
                      destination.native (), source.bytes)
               .run ())
        return false;
    }
  else
    {
      const auto previous = catalog_detail::location (old_path);
      if (catalog_detail::reserved (tx, previous)
          || !statement (tx,
                         "UPDATE locations SET path=? WHERE source=? AND "
                         "path=? AND offline=0",
                         destination.native (), source.bytes,
                         previous.native ())
                  .run ())
        return false;
    }
  if (old_path.empty ())
    statement (
        tx,
        "UPDATE versions SET location=? WHERE source=? AND location IS NULL",
        destination.native (), source.bytes)
        .run ();
  auto change = catalog_detail::affected (tx, source);
  tx.commit ();
  events.publish (std::move (change));
  return true;
}
}
