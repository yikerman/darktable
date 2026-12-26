/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/backup.h"
#include "catalog/photo_groups.h"
#include "catalog/retention.h"
#include "tests/unit/RECORDS/state.h"

#include <algorithm>
#include <csignal>
#include <fstream>
#include <optional>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace dt;
using namespace std::chrono_literals;
using cases::check;
namespace fs = std::filesystem;

// an omitted delay interrupts a real write to the copy or rollback
// journal, even if all the timed trials miss under load
static bool
_kill (auto action, std::optional<std::chrono::microseconds> delay = {})
{
  const auto child = fork ();
  check (child >= 0); // kill(-1) would reach every process of the user
  if (child == 0)
    {
      try
        {
          if (!delay)
            {
              constexpr rlimit limit{ 256 * 1024, 256 * 1024 };
              check (std::signal (SIGXFSZ,
                                  [] (int) { kill (getpid (), SIGKILL); })
                         != SIG_ERR
                     && setrlimit (RLIMIT_FSIZE, &limit) == 0);
            }
          action ();
        }
      catch (...)
        {
          _exit (1);
        }
      _exit (0);
    }
  if (delay)
    {
      std::this_thread::sleep_for (*delay);
      kill (child, SIGKILL);
    }
  int status;
  check (waitpid (child, &status, 0) == child);
  if (WIFSIGNALED (status))
    {
      check (WTERMSIG (status) == SIGKILL);
      return true;
    }
  check (delay && WIFEXITED (status) && WEXITSTATUS (status) == 0);
  return false;
}

static auto
_duration (auto action)
{
  const auto start = std::chrono::steady_clock::now ();
  action ();
  return std::chrono::duration_cast<std::chrono::microseconds> (
      std::chrono::steady_clock::now () - start);
}

static bool
_open (const fs::path &path)
{
  auto store = catalog_store::read_only (path);
  cases::check_groups (store);
  return statement (store, "SELECT 1 FROM pragma_integrity_check() WHERE "
                           "integrity_check='ok'")
      .step ();
}

static void
_grouping (const cases::profile &paths, const std::vector<version_id> &ids)
{
  edit_events events;
  const auto state = [&]
    {
      catalog_store store (paths.database); // recovers the journal
      cases::check_groups (store);
      return cases::library_state (store);
    };
  const auto apart = state ();
  const auto act = [&] (auto action)
    {
      return [&, action]
        {
          catalog_store store (paths.database);
          action (store);
        };
    };
  const auto join = act ([&] (catalog_store &store)
                           { group_versions (store, events, ids); });
  const auto take = act (
      [&] (catalog_store &store)
        { remove_versions (store, events, std::span (ids).first (1)); });
  facts_change change;
  const auto whole
      = _duration (act ([&] (catalog_store &store)
                          { change = group_versions (store, events, ids); }));
  const auto together = state ();
  act ([&] (catalog_store &store)
         { check (undo_facts (store, events, change)); }) ();
  int before = 0, after = 0;
  constexpr int trials = 30;
  for (int i = 0; i < trials; ++i)
    {
      _kill (join, whole * i / (trials - 6));
      const auto now = state ();
      check (now == apart || now == together);
      ++(now == apart ? before : after);
      if (now == together)
        act ([&] (catalog_store &store)
               { check (undo_facts (store, events, change)); }) ();
    }
  join ();
  const auto group = [&]
    {
      catalog_store store (paths.database);
      return read_place (store, ids[1])->group;
    };
  const auto identity = group ();
  _kill (take, whole / 2);
  state ();
  check (group () == identity);
  std::printf ("%d trials ended before and %d after grouping\n", before,
               after);
}

static void
_backups (const cases::profile &paths)
{
  const auto &catalog = paths.database;
  const auto stamped = [&] (const char *stamp)
    { return fs::path (catalog.string () + ".backup-" + stamp); };
  const auto files = [&] { return list_backups (catalog); };
  check (files ().empty ());
  const auto first = back_up_catalog (catalog, 24h, 3);
  check (first && files ().size () == 1 && files ()[0].file == *first
         && _open (*first));
  check (std::chrono::system_clock::now () - files ()[0].created < 60s);
  check (!back_up_catalog (catalog, 24h, 3) && files ().size () == 1);

  // only names of this form belong to the rotation, and the oldest go
  for (const char *name : { "20200101T000000Z", "20200102T000000Z",
                            "20200103T000000Z", "20209901T000000Z", "mine" })
    fs::copy_file (*first, stamped (name));
  fs::copy_file (*first, catalog.string () + ".v5");
  check (files ().size () == 4
         && files ()[1].file == stamped ("20200103T000000Z"));
  std::this_thread::sleep_for (1100ms);
  const auto second = back_up_catalog (catalog, 1s, 3);
  check (second && files ().size () == 3 && files ()[0].file == *second
         && files ()[1].file == *first
         && files ()[2].file == stamped ("20200103T000000Z"));
  check (fs::exists (stamped ("mine"))
         && fs::exists (catalog.string () + ".v5")
         && fs::exists (stamped ("20209901T000000Z")));

  // a failed copy deletes nothing
  fs::permissions (paths.home, fs::perms::owner_read | fs::perms::owner_exec);
  try
    {
      back_up_catalog (catalog, 0s, 1);
      check (geteuid () == 0);
    }
  catch (const std::system_error &)
    {
      check (files ().size () == 3);
    }
  fs::permissions (paths.home, fs::perms::owner_all);

  // a clock that was once ahead does not stop later backups
  fs::rename (stamped ("20200103T000000Z"), stamped ("29990101T000000Z"));
  std::this_thread::sleep_for (1100ms);
  check (back_up_catalog (catalog, 24h, 9).has_value ());
  fs::remove (stamped ("29990101T000000Z"));

  const auto action = [&] { back_up_catalog (catalog, 0s, 2); };
  std::this_thread::sleep_for (1100ms);
  const auto whole = _duration (action);
  const auto partial = [&]
    {
      return std::ranges::count_if (
          fs::directory_iterator (paths.home),
          [] (const auto &entry)
            {
              return entry.path ().filename ().string ().starts_with (
                  ".darktable-");
            });
    };
  int interrupted = 0;
  auto left = partial ();
  for (int i = 0; i <= 12; ++i)
    {
      std::this_thread::sleep_for (1000ms);
      interrupted += i ? _kill (action, whole * i / 12) : _kill (action);
      if (!i)
        check (partial () > 0);
      left = std::max (left, partial ());
      const auto present = files ();
      check (present.size () >= 2);
      for (const auto &backup : present)
        check (_open (backup.file));
      check (_open (catalog));
    }
  check (interrupted && left);
  std::printf ("%d backups interrupted, %d partial files\n", interrupted,
               int (left));
  for (const auto &entry : fs::directory_iterator (paths.home))
    if (entry.path ().filename ().string ().starts_with (".darktable-"))
      fs::last_write_time (entry.path (),
                           fs::file_time_type::clock::now () - 25h);
  std::ofstream (paths.home / ".darktable-recent")
      << "a copy in progress has six characters";
  std::ofstream (paths.home / ".darktable-abcdef") << "another process";
  std::this_thread::sleep_for (1100ms);
  action ();
  check (partial () == 2 && files ().size () == 2);

  const auto restored = paths.output / "restored";
  catalog_store::restore (files ()[0].file, restored);
  check (_open (restored)
         && cases::library_state (*std::make_unique<catalog_store> (restored))
                == cases::library_state (
                    *std::make_unique<catalog_store> (catalog)));
}

// a run at startup that is killed has either not happened or finished
static void
_collection (const cases::profile &paths, version_id id)
{
  const auto make = [&]
    {
      catalog_store store (paths.database);
      catalog_write tx (store);
      statement (tx,
                 "INSERT INTO revisions(source,edit) SELECT "
                 "source,randomblob(1000) FROM versions,"
                 " (WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 "
                 "FROM n WHERE i<20000) SELECT i FROM n)"
                 " WHERE id=?",
                 id.value)
          .run ();
      statement (tx,
                 "UPDATE versions SET head=(SELECT max(id) FROM revisions) "
                 "WHERE id=?",
                 id.value)
          .run ();
      tx.commit ();
    };
  const auto count = [&]
    {
      catalog_store store (paths.database); // recovers the journal
      cases::check_groups (store);
      check (statement (store,
                        "SELECT 1 FROM versions JOIN revisions r ON r.id=head "
                        "WHERE versions.id=?",
                        id.value)
                 .step ());
      statement rows (store, "SELECT count(*) FROM revisions");
      rows.step ();
      return rows.integer (0);
    };
  const auto action = [&] { collect_unreachable (paths.database, {}); };
  make ();
  const auto whole = _duration (action);
  check (count () == 1);
  int interrupted = 0;
  for (int i = 0; i <= 8; ++i)
    {
      make ();
      const auto all = count ();
      interrupted += i ? _kill (action, whole * i / 9) : _kill (action);
      const auto now = count ();
      check (now == all || (i && now == 1));
      action ();
      check (count () == 1);
    }
  check (interrupted);
  std::printf ("%d collections interrupted\n", interrupted);
}

int
main ()
{
  // use the build filesystem instead of a temporary RAM filesystem
  setenv ("TMPDIR", fs::current_path ().c_str (), 1);
  const cases::profile paths;
  std::vector<version_id> ids;
  {
    catalog_store store (paths.database);
    edit_events events;
    for (char name = 'a'; name < 'f'; ++name)
      {
        const auto path = paths.output / std::string (1, name);
        std::ofstream (path) << name;
        ids.push_back (import_source (store, events, path));
      }
    // enough for SQLite to write the copy in several parts
    catalog_write tx (store);
    statement (tx,
               "INSERT INTO assets SELECT randomblob(32),randomblob(4000000)"
               " FROM (VALUES(1),(2),(3),(4),(5),(6),(7),(8))")
        .run ();
    tx.commit ();
  }
  _grouping (paths, ids);
  _backups (paths);
  _collection (paths, ids[1]);
}
