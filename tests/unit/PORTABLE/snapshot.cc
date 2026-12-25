/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "catalog/portable.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <fstream>

using namespace dt;
namespace fs = std::filesystem;

static bool
_rejects (auto call)
{
  try
    {
      call ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  catch (const catalog_error &)
    {
      return true;
    }
  return false;
}

static void
_damage (const fs::path &path, const char *sql)
{
  sqlite3 *db;
  if (sqlite3_open (path.c_str (), &db))
    throw std::runtime_error ("cannot open fixture");
  if (sqlite3_exec (db, sql, nullptr, nullptr, nullptr))
    throw std::runtime_error ("cannot damage fixture");
  sqlite3_close (db);
}

static auto
_counts (catalog_store &store)
{
  statement row (
      store, "SELECT (SELECT count(*) FROM versions),(SELECT count(*) FROM "
             "revisions),"
             "(SELECT count(*) FROM sources),(SELECT count(*) FROM assets),"
             "(SELECT count(*) FROM embedded_originals)");
  row.step ();
  return std::array{ row.integer (0), row.integer (1), row.integer (2),
                     row.integer (3), row.integer (4) };
}

int
main ()
{
  cases::profile paths;
  const auto path = paths.home / "original";
  std::ofstream (path) << "a";
  const auto a = pinned_source::read (path).value ();
  const pinned_source b (std::array<std::uint8_t, 1>{ 2 }),
      c (std::array<std::uint8_t, 1>{ 3 });
  const pinned_asset raster (std::array<std::uint8_t, 3>{ 9, 5, 2 }),
      profile (std::array<std::uint8_t, 1>{ 7 });
  const instance_id first{ 9 };
  edit child{};
  child.source = c.id ();
  child.stack = { { first, exposure_settings{ 2 }, false, mask_id{ 3 } } };
  child.masks = {
    { mask_id{ 2 }, { first, raster.id () } },
    { mask_id{ 3 },
      { first, mask_group{ { mask_id{ 2 }, DT_MASKS_COMBINE_REPLACE } } } }
  };
  edit layer{};
  layer.source = b.id ();
  layer.stack = { { first, exposure_settings{ -1 } },
                  { instance_id{ 4 },
                    overlay_settings{ revision_id{ 90 }, first }, false } };
  edit root{};
  root.source = a.id ();
  root.stack = { { first, overlay_settings{ revision_id{ 1 }, first } },
                 { instance_id{ 4 },
                   overlay_settings{ revision_id{ 1 }, first }, false } };
  root.output = { DT_COLORSPACE_FILE, "proof.icc",
                  DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 };
  root.output_profile = profile.id ();
  revision_resources resources;
  resources.revisions.emplace (revision_id{ 1 },
                               std::make_shared<const edit> (layer));
  resources.revisions.emplace (revision_id{ 90 },
                               std::make_shared<const edit> (child));
  resources.originals = { { a.id (), a }, { b.id (), b }, { c.id (), c } };
  resources.assets = { { raster.id (), raster }, { profile.id (), profile } };
  const auto document
      = resolve_authored (std::make_shared<const edit> (root), resources);

  const auto embedded = paths.output / "embedded",
             referenced = paths.output / "referenced";
  export_portable (embedded, document, portable_originals::embed);
  auto offline = document;
  offline.resources.originals.at (c.id ()).reset ();
  export_portable (referenced, offline, portable_originals::reference);
  const auto unpublished = paths.output / "fail";
  if (!_rejects (
          [&]
            {
              export_portable (unpublished, offline,
                               portable_originals::embed);
            })
      || fs::exists (unpublished))
    return 1;
  if (!_rejects ([&] { catalog_store wrong (embedded); })
      || !_rejects ([&] { catalog_store::restore (embedded, unpublished); })
      || fs::exists (unpublished))
    return 2;
  {
    auto package = catalog_store::read_only (embedded);
    if (_counts (package) != std::array<std::int64_t, 5>{ 0, 3, 3, 5, 3 }
        || statement (package, "SELECT 1 FROM locations").step ())
      return 3;
  }

  edit_events events;
  version_id imported;
  revision_id existing;
  {
    catalog_store store (paths.database);
    const auto original
        = *find_version (store, import_source (store, events, path));
    edit initial{};
    initial.source = a.id ();
    existing
        = *save_revision (store, events, original,
                          std::make_shared<const edit> (initial), resources);
    if (existing.value != 1)
      return 4;
    const auto saved = pinned_source::read (paths.database)->id ();
    try
      {
        export_portable (paths.database, document, portable_originals::embed);
        return 5;
      }
    catch (const std::system_error &e)
      {
        if (e.code () != std::errc::file_exists)
          throw;
      }
    if (pinned_source::read (paths.database)->id () != saved)
      return 6;
    int notices = 0;
    auto watch = events.subscribe (
        [&] (const edit_event &event)
          {
            const auto &change = std::get<catalog_change> (event);
            if (!find_version (store, change.versions.back ()))
              throw std::logic_error ("premature publication");
            ++notices;
          });
    const auto initial_counts = _counts (store);
    {
      catalog_write tx (store);
      statement (tx, "CREATE TEMP TRIGGER interrupt BEFORE INSERT ON versions"
                     " BEGIN SELECT RAISE(ABORT, 'interrupted import'); END")
          .run ();
      tx.commit ();
    }
    if (!_rejects ([&] { import_portable (store, events, embedded); })
        || _counts (store) != initial_counts || notices != 0)
      return 18;
    {
      catalog_write tx (store);
      statement (tx, "DROP TRIGGER interrupt").run ();
      tx.commit ();
    }
    const auto links = import_portable (store, events, referenced);
    if (notices != 1 || links.version == original.id
        || links.missing.size () != 2
        || std::ranges::find (links.missing, b.id ()) == links.missing.end ()
        || std::ranges::find (links.missing, c.id ()) == links.missing.end ())
      return 7;
    const auto partial = load_revision (store, links.head);
    if (!partial.resources.originals.at (a.id ())
        || partial.resources.originals.at (b.id ())
        || partial.resources.originals.at (c.id ()))
      return 8;
    const auto restored = import_portable (store, events, embedded);
    imported = restored.version;
    if (notices != 2 || !restored.missing.empty () || links.version == imported
        || find_version (store, original.id)->head != existing)
      return 9;

    const auto counts = _counts (store);
    const auto broken = paths.output / "broken";
    fs::copy_file (embedded, broken);
    _damage (broken, "DELETE FROM embedded_originals");
    if (!_rejects ([&] { import_portable (store, events, broken); }))
      return 10;
    _damage (referenced, "PRAGMA foreign_keys=OFF; DELETE FROM assets");
    if (!_rejects ([&] { import_portable (store, events, referenced); }))
      return 11;
    if (!_rejects ([&] { import_portable (store, events, paths.database); }))
      return 12;
    if (_counts (store) != counts
        || find_version (store, original.id)->head != existing || notices != 2)
      return 13;
  }

  fs::remove (embedded);
  std::ofstream (path) << "replaced";
  catalog_store reopened (paths.database);
  const auto result
      = load_revision (reopened, *find_version (reopened, imported)->head);
  for (const auto &[id, original] : result.resources.originals)
    if (!original || original->id () != id)
      return 14;
  if (result.resources.originals.size () != 3
      || result.resources.revisions.size () != 2
      || result.resources.assets.size () != 2)
    return 15;

  const auto middle = *layer_of (result.root->stack.front ().params)->revision;
  const auto inner
      = *layer_of (
             result.resources.revisions.at (middle)->stack.back ().params)
             ->revision;
  if (middle == existing || inner == existing || inner == middle)
    return 16;
  for (auto &item : root.stack)
    layer_of (item.params)->revision = middle;
  layer_of (layer.stack.back ().params)->revision = inner;
  if (*result.root != root || *result.resources.revisions.at (middle) != layer
      || *result.resources.revisions.at (inner) != child)
    return 17;
}
