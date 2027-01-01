/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/library.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"
#include "catalog/edit_presets.h"
#include "catalog/variables.hpp"

#include <algorithm>

namespace dt
{
static void
_pair (catalog_write &tx, version_id id, const photo_import &photo)
{
  const auto folder = photo.location.parent_path () / "";
  const auto stem = photo.location.stem ().native ();
  std::optional<std::int64_t> group;
  {
    // '/' follows '.', so this is every name that starts with the stem and a
    // dot
    statement rows (tx,
                    "SELECT filename,photo_group FROM locations l JOIN "
                    "versions v ON v.location=l.path"
                    " WHERE folder=? AND filename>=? AND filename<? AND "
                    "offline=0 AND removed=0 AND l.source<>?"
                    " ORDER BY v.id",
                    folder.native (), stem + ".", stem + "/",
                    photo.defaults->source.bytes);
    while (!group && rows.step ())
      if (std::filesystem::path (rows.text (0)).stem () == stem)
        group = rows.integer (1);
  }
  if (!group)
    return;
  statement (tx, "UPDATE versions SET photo_group=? WHERE id=?", *group,
             id.value)
      .run ();
  if (photo.metadata.at ("kind") == "raw")
    statement (tx,
               "UPDATE photo_groups SET leader=? WHERE id=? AND EXISTS"
               " (SELECT 1 FROM versions v JOIN source_metadata m ON "
               "m.source=v.source"
               " WHERE v.id=leader AND m.key='kind' AND m.value<>'raw')",
               id.value, *group)
        .run ();
}

static void
_initial_facts (catalog_store &store, catalog_write &tx, version_id id,
                const photo_import &photo)
{
  facts_change described;
  if (!photo.calculated)
    return catalog_detail::change_version (tx, id, photo.initial, described);

  const auto &fields = *photo.calculated;
  output_variables v{ .path = photo.location.filename (),
                      .jobcode = "import",
                      .id = id,
                      .next_id = next_image_id (store),
                      .stars
                      = *photo.initial.rejected ? -1 : *photo.initial.rating,
                      .environment
                      = { fields.time, fields.username, {}, {}, {} } };
  // import expressions see camera facts before descriptive metadata or tags.
  // never copy a private field or location into a public description
  for (const auto &field : camera_fields ())
    if (field.key != "gps" && field.key != "artist" && field.key != "copyright"
        && field.key != "description")
      if (const auto item = photo.metadata.find (std::string (field.key));
          item != photo.metadata.end ())
        v.metadata.insert (*item);
  v.metadata.try_emplace ("capture_time", fields.modified);

  auto initial = photo.initial;
  for (const auto &[key, pattern] : fields.patterns)
    {
      auto text = expand_variables (pattern, v, variable_context::text);
      initial.metadata[key] = text.empty () ? pattern : std::move (text);
    }
  catalog_detail::change_version (tx, id, initial, described);
}

bool
known_camera_file (catalog_store &store, std::string_view basename,
                   std::int64_t modified)
{
  return statement (
             store,
             "SELECT 1 FROM camera_imports c JOIN versions v ON v.id=c.version"
             " WHERE c.basename=? AND c.modified=? AND v.removed=0",
             basename, modified)
      .step ();
}

std::vector<version_id>
import_photos (catalog_store &store, edit_events &events,
               std::span<const photo_import> photos)
{
  catalog_change notice;
  std::vector<version_id> versions;
  catalog_write tx (store);
  for (const auto &photo : photos)
    {
      const auto source = photo.defaults->source;
      const auto id
          = catalog_detail::bind_source (tx, source, photo.location, notice);
      if (read_metadata (store, source) != photo.metadata)
        {
          catalog_detail::write_source (tx, source, photo.metadata);
          const auto siblings = catalog_detail::affected (tx, source);
          notice.versions.insert (notice.versions.end (),
                                  siblings.versions.begin (),
                                  siblings.versions.end ());
        }
      for (const auto &input : photo.inputs)
        statement (tx,
                   "INSERT INTO derivations(source,input,settings) "
                   "VALUES(?,?,?) ON CONFLICT DO NOTHING",
                   source.bytes, input.source.bytes, input.settings)
            .run ();

      const auto version = find_version (store, id).value ();
      if (!version.head)
        {
          catalog_detail::save_initial (store, tx, version, photo.defaults,
                                        photo.metadata, {}, {},
                                        photo.prepared);
          _initial_facts (store, tx, id, photo);
          _pair (tx, id, photo);
          notice.versions.push_back (id);
        }
      // a transfer can restore the original of an already edited version
      if (const auto &file = photo.camera)
        statement (tx,
                   "INSERT INTO camera_imports(version,basename,modified) "
                   "VALUES(?,?,?)"
                   " ON CONFLICT(version) DO UPDATE SET "
                   "basename=excluded.basename,modified=excluded.modified",
                   id.value, file->basename, file->modified)
            .run ();
      versions.push_back (id);
    }

  std::ranges::sort (notice.versions);
  notice.versions.erase (
      std::unique (notice.versions.begin (), notice.versions.end ()),
      notice.versions.end ());
  tx.commit ();
  if (!notice.versions.empty ())
    events.publish (std::move (notice));
  return versions;
}

facts_change
refresh_photos (catalog_store &store, edit_events &events,
                std::span<const photo_import> photos)
{
  catalog_write tx (store);
  catalog_detail::record_scope scope;
  for (const auto &photo : photos)
    {
      if (source_versions (store, photo.defaults->source).empty ())
        throw std::invalid_argument ("unknown original");
      scope.sources.insert (photo.defaults->source);
    }
  const auto change = catalog_detail::observe (
      tx, scope,
      [&]
        {
          for (const auto &photo : photos)
            catalog_detail::write_source (tx, photo.defaults->source,
                                          photo.metadata);
        });
  catalog_detail::publish (tx, events, change);
  return change;
}

std::vector<derived_input>
derived_from (catalog_store &store, source_id source)
{
  std::vector<derived_input> inputs;
  statement rows (
      store,
      "SELECT input,settings FROM derivations WHERE source=? ORDER BY rowid",
      source.bytes);
  while (rows.step ())
    {
      auto &input = inputs.emplace_back (source_id{}, rows.text (1));
      std::ranges::copy (rows.blob (0), input.source.bytes.begin ());
    }
  return inputs;
}

library_item
read_item (catalog_store &store, version_id id)
{
  // keep a single SQLite read snapshot while assembling the owned result
  statement row (store, "SELECT 1 FROM versions WHERE id=? AND removed=0",
                 id.value);
  if (!row.step ())
    throw std::invalid_argument ("unknown version");
  auto version = find_version (store, id).value ();
  return { version, read_facts (store, id),
           read_metadata (store, version.source) };
}

std::vector<file_intent>
recover_file_ops (catalog_store &store, edit_events &events)
{
  for (const auto &item : pending_file_ops (store))
    reconcile_file_op (store, events, item.id);
  return pending_file_ops (store);
}
}
