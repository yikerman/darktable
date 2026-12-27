/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/schema.h"
#include "catalog/library.h"
#include "catalog/local_copy.h"
#include "catalog/photo_groups.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/UPGRADE/stored.h"

#include <csignal>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;
using cases::check;
namespace fs = std::filesystem;

static void
_interrupt (const file_intent &item)
{
  const auto pid = fork ();
  if (pid == 0)
    {
      apply_file_op (item);
      raise (SIGKILL);
      _exit (2);
    }
  int code = 0;
  check (pid > 0 && waitpid (pid, &code, 0) == pid && WIFSIGNALED (code)
         && WTERMSIG (code) == SIGKILL);
}

static bool
_constraint (auto apply)
{
  try
    {
      apply ();
    }
  catch (const catalog_error &err)
    {
      return (err.code & 255) == SQLITE_CONSTRAINT;
    }
  return false;
}

static void
_upgrade (const cases::profile &paths)
{
  const auto old = paths.output / "v6";
  cases::restore_dump (old, "catalog-5.sql");
  cases::run_raw (
      old, std::string (catalog_steps ().front ())
               + "PRAGMA user_version=6;DELETE FROM locations;"
                 "INSERT INTO locations(path,source,offline) SELECT "
                 "'/a/local',id,1 FROM sources;"
                 "INSERT INTO locations(path,source) SELECT '/z/original',id "
                 "FROM sources;"
                 "INSERT INTO locations(path,source) SELECT '/b/alias',id "
                 "FROM sources;"
                 "INSERT INTO file_intents(source,kind,old_path,new_path) "
                 "SELECT id,'move','/z/original','/c/new' FROM sources;");
  catalog_store upgraded (old);
  check (fs::exists (old.string () + ".v6"));
  check (version_location (upgraded, { 1 }) == "/b/alias");
  check (pending_file_ops (upgraded).at (0).purpose == file_purpose::file);
  check (!statement (upgraded, "PRAGMA foreign_key_check").step ());
  check (_constraint (
      [&]
        {
          catalog_write tx (upgraded);
          statement (tx, "UPDATE versions SET location='/a/local'").run ();
          tx.commit ();
        }));
}

static void
_reimport (const cases::profile &paths)
{
  catalog_store store (paths.home / "other.db");
  edit_events events;
  const auto x = paths.home / "first.raw", y = paths.output / "first.raw";
  std::ofstream (x) << "identical";
  const auto a = import_source (store, events, x);
  const auto source = find_version (store, a)->source;
  const auto copy = plan_file_op (store, source, file_operation::copy, x, y,
                                  file_purpose::file, std::array{ a });
  check (execute_file_op (store, events, copy) == file_state::complete);
  const auto c = location_versions (store, y).at (0);
  check (remove_version (store, events, c));
  const auto d = import_source (store, events, y);
  check (d != a && d != c && version_location (store, d) == y
         && version_location (store, a) == x);
  fs::remove (y);
  check (cases::rejected (
      [&]
        {
          plan_file_op (store, source, file_operation::erase, x, {},
                        file_purpose::file, std::array{ a });
        }));
  check (remove_version (store, events, d));
  std::ofstream (y) << "replaced";
  const auto e = import_source (store, events, y);
  check (find_version (store, e)->source != source
         && version_location (store, e) == y);
  check (version_location (store, a) == x
         && find_version (store, a)->source == source);
}

static void
_interrupted_delete (const cases::profile &paths)
{
  catalog_store store (paths.home / "delete.db");
  edit_events events;
  const auto x = paths.home / "x", y = paths.home / "y",
             away = paths.home / "away";
  fs::create_directory (x);
  fs::create_directory (y);
  const auto a = x / "image", b = y / "image";
  std::ofstream (a) << "same bytes";
  fs::copy_file (a, b);
  const auto first = import_source (store, events, a);
  const auto second = import_source (store, events, b);
  const auto source = find_version (store, first)->source;
  const auto plan = [&]
    {
      return plan_file_op (store, source, file_operation::erase, a, {},
                           file_purpose::file, std::array{ first });
    };
  fs::rename (y, away);
  fs::create_directory_symlink (x, y);
  check (cases::rejected (plan));
  fs::remove (y);
  fs::rename (away, y);
  const auto intent = plan ();
  _interrupt (intent);
  fs::rename (y, away);
  check (recover_file_ops (store, events).size () == 1
         && find_version (store, first) && fs::exists (intent.staged));
  fs::rename (away, y);
  const auto saved = paths.home / "saved-original";
  fs::rename (intent.staged, saved);
  fs::copy_file (saved, intent.staged);
  check (recover_file_ops (store, events).size () == 1
         && fs::exists (intent.staged));
  fs::rename (saved, intent.staged);
  check (recover_file_ops (store, events).empty ()
         && !find_version (store, first)
         && version_location (store, second) == b && fs::exists (b));
  cases::check_groups (store);
}

int
main ()
{
  cases::profile paths;
  _upgrade (paths);
  {
    catalog_store store (paths.home / "rolls.db");
    edit_events events;
    const auto old = paths.home / "roll", next = paths.home / "relinked";
    fs::create_directories (old / "sub");
    fs::create_directory (next);
    const auto photo = old / "sub" / "image";
    std::ofstream (photo) << "photo";
    const auto id = import_source (store, events, photo);
    fs::create_directory_symlink (old / "sub", next / "sub");
    check (!relink_roll (store, events, read_roll (store, old, true), next));
    check (version_location (store, id) == photo);
  }
  _reimport (paths);
  _interrupted_delete (paths);
  const auto a = paths.home / "orig.tif", b = paths.output / "orig.tif",
             c = paths.output / "new.tif";
  std::ofstream (a) << "bytes";
  const auto source = pinned_source::read (a)->id ();
  edit_events events;
  version_id first, second;
  file_intent copying;
  {
    catalog_store store (paths.database);
    first = import_source (store, events, a);
    second = duplicate_version (store, events, first);
    change_facts (store, events, std::array{ second }, { .rating = 5 });
    copying = plan_file_op (store, source, file_operation::copy, a, b,
                            file_purpose::file, std::array{ first, second });
    check (_constraint ([&] { remove_version (store, events, first); }));
    check (statement (store, "SELECT 1 FROM intent_versions WHERE version=?",
                      first.value)
               .step ());
    store.backup (paths.home / "saved");
  }
  _interrupt (copying);
  for (const auto &file : { paths.database, paths.home / "saved" })
    {
      auto store = catalog_store::maintenance (file);
      check (recover_file_ops (store, events).empty ()
             && recover_file_ops (store, events).empty ());
      check (location_versions (store, a) == std::vector{ first, second });
      auto copies = location_versions (store, b);
      check (copies.size () == 2 && copies[0] != first && copies[1] != second);
      check (read_place (store, copies.front ())->leader == copies.front ()
             && read_place (store, copies.back ())->leader == copies.front ()
             && !read_place (store, copies.front ())->position);
      check (read_facts (store, copies[1]).rating == 5
             && !read_facts (store, copies[0]).rating);
      check (read_roll (store, paths.output).versions == copies);
      check (import_source (store, events, b) == copies[0]);
      check (!statement (store, "PRAGMA foreign_key_check").step ());
    }

  file_intent moving;
  {
    catalog_store store (paths.database);
    moving = plan_file_op (store, source, file_operation::move, b, c);
    try
      {
        auto other = catalog_store::maintenance (paths.database);
        return 2;
      }
    catch (const catalog_error &e)
      {
        check (e.busy ());
      }
    check (pending_file_ops (store).size () == 1);
  }
  _interrupt (moving);
  std::ofstream (b) << "unrelated";
  const auto other = pinned_source::read (b)->id ();
  {
    auto store = catalog_store::maintenance (paths.database);
    check (recover_file_ops (store, events).empty ());
    const auto copies = location_versions (store, c);
    check (copies.size () == 2 && location_versions (store, b).empty ());
    const auto third = import_source (store, events, b);
    check (_constraint (
        [&]
          {
            catalog_write tx (store);
            statement (tx, "UPDATE versions SET location=? WHERE id=?",
                       b.native (), first.value)
                .run ();
            tx.commit ();
          }));
    check (cases::rejected (
        [&]
          {
            plan_file_op (store, source, file_operation::erase, c, {},
                          file_purpose::file, std::array{ copies[0] });
          }));
    const auto trash = plan_file_op (store, source, file_operation::erase, c,
                                     {}, file_purpose::trash, copies);
    check (
        _constraint ([&] { duplicate_version (store, events, copies[1]); }));
    bool called = false;
    check (cases::rejected (
        [&]
          {
            execute_file_op (store, events, trash, {},
                             [&] (const fs::path &where)
                               {
                                 called = where == c;
                                 throw std::invalid_argument ("failed trash");
                               });
          }));
    check (called && fs::exists (c) && location_versions (store, c) == copies
           && pending_file_ops (store).empty ());
    const auto erase = plan_file_op (store, source, file_operation::erase, c,
                                     {}, file_purpose::file, copies);
    _interrupt (erase);
    check (recover_file_ops (store, events).empty ());
    check (!fs::exists (c) && !find_version (store, copies.front ())
           && !find_version (store, copies.back ()));
    check (fs::exists (a)
           && location_versions (store, a) == std::vector{ first, second });
    check (pinned_source::read (b)->id () == other
           && version_location (store, third) == b);

    make_local_copy (store, events, source);
    make_local_copy (store, events, source);
    auto locations = source_locations (store, source);
    check (locations.size () == 2 && locations.back ().offline);
    const auto cache = locations.back ().path;
    const auto dropping = plan_file_op (store, source, file_operation::erase,
                                        cache, {}, file_purpose::local);
    check (cases::rejected (
        [&] { plan_file_op (store, source, file_operation::erase, a); }));
    check (reconcile_file_op (store, events, dropping.id)
           == file_state::unchanged);
    const auto removing
        = plan_file_op (store, source, file_operation::erase, a);
    check (cases::rejected (
        [&] { check (drop_local_copy (store, events, source)); }));
    check (reconcile_file_op (store, events, removing.id)
           == file_state::unchanged);
    check (cases::rejected ([&] { import_source (store, events, cache); }));
    for (const bool cleanup : { false, true })
      {
        auto intent = plan_file_op (store, source, file_operation::erase,
                                    cache, {}, file_purpose::local);
        _interrupt (intent);
        if (cleanup)
          {
            catalog_write tx (store);
            statement (tx, "UPDATE file_intents SET cleanup=1 WHERE id=?",
                       intent.id)
                .run ();
            tx.commit ();
          }
        fs::rename (a, c);
        if (cleanup)
          std::ofstream (a) << "replacement";
        check (recover_file_ops (store, events).empty ());
        check (fs::exists (cache) && !fs::exists (intent.staged));
        check (std::get<resolved_source> (resolve_source (store, source))
                   .offline);
        fs::rename (c, a);
      }
    const auto owned = paths.home / "held-copy";
    fs::rename (cache, owned);
    fs::copy_file (owned, cache);
    check (cases::rejected (
        [&] { check (drop_local_copy (store, events, source)); }));
    check (fs::exists (cache));
    fs::rename (owned, cache);
    fs::rename (a, c);
    check (std::get<resolved_source> (resolve_source (store, source)).offline);
    check (!drop_local_copy (store, events, source) && fs::exists (cache));
    change_facts (store, events, std::array{ first },
                  { .metadata = { { "title", "offline" } } });
    std::ofstream (a) << "replacement";
    check (!drop_local_copy (store, events, source) && fs::exists (cache));
    fs::rename (c, a);
    check (drop_local_copy (store, events, source) && !fs::exists (cache));
    check (
        !std::get<resolved_source> (resolve_source (store, source)).offline);
    check (read_facts (store, first).metadata.at ("title") == "offline");
    check (!statement (store, "PRAGMA foreign_key_check").step ());
    make_local_copy (store, events, source);
    const auto former = source_locations (store, source).back ().path;
    const auto interrupted = plan_file_op (
        store, source, file_operation::erase, former, {}, file_purpose::local);
    _interrupt (interrupted);
    fs::rename (a, c);
    std::ofstream (former) << "different";
    const auto occupant = pinned_source::read (former)->id ();
    {
      catalog_write tx (store);
      statement (
          tx,
          "CREATE TEMP TRIGGER interrupt BEFORE DELETE ON file_intents"
          " WHEN OLD.cleanup=1 BEGIN SELECT raise(ABORT,'interrupted'); END")
          .run ();
      tx.commit ();
    }
    check (_constraint ([&] { recover_file_ops (store, events); }));
    check (!fs::exists (interrupted.staged));
    {
      catalog_write tx (store);
      statement (tx, "DROP TRIGGER interrupt").run ();
      tx.commit ();
    }
    check (recover_file_ops (store, events).empty ());
    const auto recovered = source_locations (store, source).back ().path;
    check (recovered != former
           && pinned_source::read (recovered)->id () == source);
    check (!drop_local_copy (store, events, source));
    fs::rename (c, a);
    check (drop_local_copy (store, events, source) && !fs::exists (recovered));
    check (pinned_source::read (former)->id () == occupant);
    check (!statement (store, "PRAGMA foreign_key_check").step ());
    const auto safe = paths.output / "private-refuse";
    const auto lost = plan_file_op (store, other, file_operation::erase, b, {},
                                    file_purpose::trash, std::array{ third });
    fs::rename (b, safe);
    check (reconcile_file_op (store, events, lost.id) == file_state::conflict
           && find_version (store, third));
    fs::rename (safe, b);
    check (reconcile_file_op (store, events, lost.id)
           == file_state::unchanged);
    const auto approved
        = plan_file_op (store, other, file_operation::erase, b, {},
                        file_purpose::trash, std::array{ third });
    check (execute_file_op (store, events, approved, {},
                            [&] (const fs::path &photo)
                              { fs::rename (photo, safe); })
           == file_state::complete);
    check (!find_version (store, third) && pending_file_ops (store).empty ()
           && pinned_source::read (safe)->id () == other);
    cases::check_groups (store);
  }
}
