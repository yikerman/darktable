/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/revision.h"
#include "catalog/catalog_schema/sql.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <barrier>
#include <fstream>
#include <thread>

using namespace dt;

static bool
_rejects (auto test)
{
  try
    {
      test ();
    }
  catch (const std::invalid_argument &)
    {
      return true;
    }
  return false;
}

static bool
_fails (int code, auto test)
{
  try
    {
      test ();
    }
  catch (const catalog_error &error)
    {
      return error.code == code;
    }
  return false;
}

static int
_race (const cases::profile &paths, catalog_store &reader,
       const version_info &expected, const revision_closure &image)
{
  std::barrier start (2);
  struct outcome
  {
    std::optional<revision_id> revision;
    std::vector<revision_id> published;
  };
  std::array<outcome, 2> writers;
  auto race = [&] (int index)
    {
      catalog_store writer (paths.database);
      edit_events events;
      auto listen = events.subscribe (
          [&] (const edit_event &e)
            {
              writers[index].published.push_back (
                  std::get<saved_edit> (e).revision);
            });
      auto next = *image.root;
      next.stack.push_back (
          { instance_id{ 99 }, exposure_settings{ float (index) } });
      start.arrive_and_wait ();
      writers[index].revision = save_revision (
          writer, events, expected, std::make_shared<const edit> (next),
          image.resources);
    };
  {
    std::jthread a (race, 0), b (race, 1);
  }
  if (writers[0].revision.has_value () == writers[1].revision.has_value ())
    return 40;
  const int winner = writers[0].revision ? 0 : 1;
  const auto id = *writers[winner].revision;
  if (writers[winner].published != std::vector{ id }
      || !writers[1 - winner].published.empty ())
    return 41;
  if (find_version (reader, expected.id)->head != id)
    return 42;
  const auto saved = load_revision (reader, id);
  if (saved.root->stack.back ().params.as<exposure_settings> ().ev != winner)
    return 43;
  if (*load_revision (reader, *expected.head).root != *image.root)
    return 44;
  statement count (reader, "SELECT COUNT(*) FROM revisions WHERE source=?",
                   expected.source.bytes);
  if (!count.step () || count.integer (0) != 2)
    return 45;
  return 0;
}

int
main ()
{
  const cases::profile paths;
  const auto a_path = paths.output / "A", b_path = paths.output / "B";
  std::ofstream (a_path) << "a";
  std::ofstream (b_path) << "b";
  catalog_store store (paths.database), observer (paths.database);
  edit_events events;
  const auto a = *find_version (store, import_source (store, events, a_path));
  const auto b = *find_version (store, import_source (store, events, b_path));
  int notices = 0;
  bool visible = true;
  auto watch = events.subscribe (
      [&] (const edit_event &e)
        {
          if (const auto *saved = std::get_if<saved_edit> (&e))
            {
              ++notices;
              visible &= find_version (observer, saved->version)->head
                         == saved->revision;
              catalog_write other (observer);
            }
        });

  const pinned_asset matte (std::array<std::uint8_t, 3>{ 3, 0, 8 });
  const instance_id first{ 1 };
  const mask_id shape{ 9 };
  edit nested{};
  nested.source = b.source;
  nested.stack = { { first, exposure_settings{}, false, shape } };
  nested.masks = { { shape, { first, matte.id () } } };
  const auto child = std::make_shared<const edit> (nested);
  revision_resources resources;
  resources.originals.emplace (a.source, pinned_source::read (a_path));
  resources.originals.emplace (b.source, std::nullopt);
  if (!_rejects (
          [&] { (void)save_revision (store, events, b, child, resources); }))
    return 1;
  resources.assets.emplace (matte.id (), matte);
  if (!_rejects (
          [&] { (void)save_revision (store, events, a, child, resources); }))
    return 2;
  if (notices || find_version (observer, b.id)->head)
    return 3;

  // an outer rollback cannot publish either the edit or its new asset
  {
    catalog_write tx (store);
    if (!save_revision (tx, b, child, resources)
        || find_version (observer, b.id)->head)
      return 4;
  }
  if (notices || statement (store, "SELECT 1 FROM assets").step ())
    return 5;
  const auto b1 = save_revision (store, events, b, child, resources).value ();
  if (!visible || notices != 1
      || save_revision (store, events, b, child, resources))
    return 6;

  edit parent{};
  parent.source = a.source;
  parent.stack
      = { { first, exposure_settings{} },
          { instance_id{ 2 }, overlay_settings{ b1, first }, false } };
  const pinned_asset detached (std::array<std::uint8_t, 2>{ 7, 9 });
  parent.masks.emplace (mask_id{ 12 }, mask{ first, detached.id () });
  resources.assets.emplace (detached.id (), detached);
  const auto root = std::make_shared<const edit> (parent);
  resources.revisions[b1] = root;
  if (!_rejects (
          [&] { (void)save_revision (store, events, a, root, resources); }))
    return 7;
  resources.revisions[b1] = child;
  {
    catalog_write tx (observer);
    statement (tx, "INSERT INTO assets(id,payload) VALUES(?,?)",
               detached.id ().bytes, detached.bytes ())
        .run ();
    tx.commit ();
  }
  const auto validated = resolve_authored (root, resources);
  {
    catalog_write tx (observer);
    statement (tx, "DELETE FROM assets WHERE id=?", detached.id ().bytes)
        .run ();
    tx.commit ();
  }
  if (!remove_version (store, events, b.id))
    return 8;
  std::filesystem::remove (b_path);
  const auto a1
      = save_revision (store, events, a, validated.root, validated.resources)
            .value ();
  auto loaded = load_revision (observer, a1);
  if (!visible || notices != 2 || *loaded.root != parent
      || *loaded.resources.revisions.at (b1) != nested
      || !std::ranges::equal (
          loaded.resources.assets.at (matte.id ()).bytes (), matte.bytes ())
      || !std::ranges::equal (
          loaded.resources.assets.at (detached.id ()).bytes (),
          detached.bytes ())
      || loaded.resources.originals.at (b.source)
      || !loaded.resources.originals.at (a.source))
    return 9;
  const auto head = *find_version (store, a.id);

  // reclaim an unattached revision after the caller validated it
  revision_id missing;
  {
    catalog_write tx (store);
    missing = insert_revision (tx, child, resources);
    tx.commit ();
  }
  parent.stack.back ().params = overlay_settings{ missing, {} };
  resources.revisions[missing] = child;
  auto pending
      = resolve_authored (std::make_shared<const edit> (parent), resources);
  {
    catalog_write tx (observer);
    statement (tx, "DELETE FROM revisions WHERE id=?", missing.value).run ();
    tx.commit ();
  }
  if (!_rejects (
          [&]
            {
              (void)save_revision (store, events, head, pending.root,
                                   pending.resources);
            }))
    return 10;
  if (notices != 2 || find_version (observer, a.id)->head != a1)
    return 11;

  // a content ID already in the catalog must still name the same bytes
  {
    const pinned_asset bad (std::array<std::uint8_t, 1>{ 55 });
    auto copy = *root;
    copy.masks.emplace (shape, mask{ first, bad.id () });
    auto supplied = resources;
    supplied.assets.emplace (bad.id (), bad);
    catalog_write tx (store);
    statement (tx, "INSERT INTO assets(id,payload) VALUES(?,?)",
               bad.id ().bytes, matte.bytes ())
        .run ();
    if (!_fails (SQLITE_CORRUPT,
                 [&]
                   {
                     (void)save_revision (tx, head,
                                          std::make_shared<const edit> (copy),
                                          supplied);
                   }))
      return 17;
  }

  // a deferred constraint fails at the outer commit, after the head UPDATE
  {
    catalog_write tx (store);
    statement (tx,
               "CREATE TEMP TRIGGER fail_save AFTER UPDATE OF head ON versions"
               " BEGIN INSERT INTO revision_assets "
               "VALUES(NEW.head,zeroblob(32)); END")
        .run ();
    tx.commit ();
  }
  if (!_fails (
          SQLITE_CONSTRAINT,
          [&] { (void)save_revision (store, events, head, root, resources); }))
    return 12;
  if (notices != 2 || find_version (observer, a.id)->head != a1)
    return 13;

  // cap this connection at its current page count to force a real SQLITE_FULL
  {
    catalog_store limited (paths.database);
    {
      catalog_write tx (limited);
      statement cap (tx, "PRAGMA max_page_count=1");
      if (!cap.step ())
        return 14;
      tx.commit ();
    }
    const pinned_asset huge (std::vector<std::uint8_t> (1 << 20, 42));
    auto next = *root;
    next.masks.emplace (shape, mask{ first, huge.id () });
    resources.assets.emplace (huge.id (), huge);
    if (!_fails (SQLITE_FULL,
                 [&]
                   {
                     (void)save_revision (limited, events, head,
                                          std::make_shared<const edit> (next),
                                          resources);
                   }))
      return 15;
    if (notices != 2 || find_version (observer, a.id)->head != a1
        || statement (observer, "SELECT 1 FROM assets WHERE id=?",
                      huge.id ().bytes)
               .step ())
      return 16;
  }
  return _race (paths, observer, head, loaded);
}
