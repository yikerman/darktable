/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/schema.h"
#include "catalog/catalog_schema/sql.h"
#include "catalog/portable.h"
#include "catalog/retention.h"
#include "tests/unit/UPGRADE/stored.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using namespace dt;
namespace fs = std::filesystem;

// the application's steps are linked from a library. the test replaces them by
// the same ones followed by its own
#define catalog_steps released_steps
#include "catalog/catalog_schema/steps.cc"
#undef catalog_steps

static std::vector<const char *> _steps;
std::span<const char *const>
dt::catalog_steps ()
{
  return _steps;
}

// replacing a table that owns others through ON DELETE CASCADE needs foreign
// keys off. the large rows make SQLite write to the file before the commit
static constexpr const char *_replace_tags = R"SQL(
SELECT interrupt(1);
CREATE TABLE new_tags(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  name TEXT UNIQUE NOT NULL,
  category INTEGER NOT NULL DEFAULT 0 CHECK(category IN (0,1)),
  hidden INTEGER NOT NULL DEFAULT 0 CHECK(hidden IN (0,1))
) STRICT;
INSERT INTO new_tags SELECT * FROM tags;
DROP TABLE tags;
ALTER TABLE new_tags RENAME TO tags;
CREATE TABLE scratch(data BLOB) STRICT;
INSERT INTO scratch SELECT zeroblob(1000000) FROM (VALUES(1),(2),(3),(4),(5),(6),(7),(8));
SELECT interrupt(2);
)SQL";
static constexpr const char *_annotate_tags = R"SQL(
DROP TABLE scratch;
ALTER TABLE tags RENAME COLUMN hidden TO private;
ALTER TABLE tags ADD COLUMN note TEXT NOT NULL DEFAULT '';
UPDATE tags SET note='tag ' || name;
SELECT interrupt(3);
)SQL";
static const std::vector<const char *> _test_steps = []
  {
    std::vector<const char *> steps (released_steps ().begin (),
                                     released_steps ().end ());
    steps.insert (steps.end (), { _replace_tags, _annotate_tags });
    return steps;
  }();
static const int _last = first_catalog + int (_test_steps.size ());

static int _interrupted = 0;

static int
_add_functions (sqlite3 *db, char **, const void *)
{
  sqlite3_commit_hook (
      db,
      [] (void *data)
        {
          if (_interrupted == 4
              && !sqlite3_db_readonly (static_cast<sqlite3 *> (data), "main")
              && sqlite3_total_changes (static_cast<sqlite3 *> (data)))
            raise (SIGKILL);
          return 0;
        },
      db);
  return sqlite3_create_function (
      db, "interrupt", 1, SQLITE_UTF8, nullptr,
      [] (sqlite3_context *context, int, sqlite3_value **args)
        {
          if (sqlite3_value_int (args[0]) == _interrupted)
            raise (SIGKILL);
          sqlite3_result_null (context);
        },
      nullptr, nullptr);
}

static bool
_fails (int code, std::string_view reason, auto action)
{
  try
    {
      action ();
    }
  catch (const catalog_error &e)
    {
      return e.code == code
             && std::string_view (e.what ()).find (reason)
                    != std::string_view::npos;
    }
  return false;
}

static std::vector<std::string>
_schema (catalog_store &store)
{
  std::vector<std::string> result;
  statement rows (store, "SELECT type || name || coalesce(sql,'') FROM "
                         "sqlite_schema ORDER BY type,name");
  while (rows.step ())
    result.push_back (rows.text (0));
  return result;
}

static std::vector<std::vector<std::uint8_t>>
_edits (catalog_store &store)
{
  std::vector<std::vector<std::uint8_t>> result;
  statement rows (
      store, "SELECT edit FROM revisions UNION ALL SELECT edit FROM styles");
  while (rows.step ())
    result.emplace_back (rows.blob (0).begin (), rows.blob (0).end ());
  return result;
}

static bool
_version_is (catalog_store &store, int expected)
{
  return statement (store,
                    "SELECT 1 FROM pragma_user_version() WHERE user_version=?",
                    expected)
      .step ();
}

static bool
_new (catalog_store &store)
{
  statement row (store, "SELECT v.head, t.note, t.name, v.rating FROM "
                        "versions v JOIN version_tags x ON x.version=v.id"
                        " JOIN tags t ON t.id=x.tag");
  return _version_is (store, _last) && row.step () && row.integer (0) == 2
         && row.text (1) == "tag garden" && row.text (2) == "garden"
         && row.integer (3) == 4 && !row.step ()
         && !statement (store,
                        "SELECT 1 FROM sqlite_schema WHERE name='scratch'")
                 .step ()
         && statement (
                store,
                "SELECT 1 FROM pragma_foreign_keys() WHERE foreign_keys=1")
                .step ()
         && load_owned_revision (store, revision_id{ 2 }).root->stack.size ()
                == 3;
}

static bool
_old (const fs::path &path)
{
  _steps.clear ();
  auto store = catalog_store::read_only (path);
  statement row (
      store,
      "SELECT v.rating FROM versions v JOIN version_tags x ON x.version=v.id");
  const bool good
      = _version_is (store, 5) && row.step () && row.integer (0) == 4;
  _steps = _test_steps;
  return good;
}

struct workspace
{
  fs::path directory, file, saved = file.string () + ".v5";
  explicit workspace (const fs::path &dir)
      : directory (dir), file (dir / "catalog.db")
  {
    fs::remove_all (dir);
    fs::create_directory (dir);
    cases::restore_dump (file, "catalog-5.sql");
    cases::run_raw (file, "INSERT INTO tags VALUES(1,'garden'); INSERT INTO "
                          "version_tags VALUES(1,1)");
  }
};

// a lock stays beside each file that was opened
static int
_databases (const fs::path &folder)
{
  return std::ranges::count_if (
      fs::directory_iterator (folder), [] (const auto &entry)
        { return !entry.path ().string ().ends_with ("-lock"); });
}

static int
_upgrade (const cases::profile &paths)
{
  const workspace w (paths.home / "a");
  const auto original = cases::read_bytes (w.file);
  std::vector<std::vector<std::uint8_t>> edits;
  {
    catalog_store old (w.file);
    edits = _edits (old);
    if (!_version_is (old, 5) || cases::read_bytes (w.file) != original)
      return 1;

    // a connection opened by the earlier build is still in use
    _steps = _test_steps;
    if (!_fails (SQLITE_BUSY, "in use", [&] { catalog_store store (w.file); })
        || cases::read_bytes (w.file) != original || fs::exists (w.saved))
      return 2;
  }

  // reading alone never changes the file
  {
    auto reader = catalog_store::read_only (w.file);
    if (!_new (reader) || _edits (reader) != edits)
      return 3;
    if (!_fails (SQLITE_READONLY, "",
                 [&]
                   {
                     catalog_write tx (reader);
                     statement (tx, "DELETE FROM tags").run ();
                     tx.commit ();
                   }))
      return 4;
  }
  if (cases::read_bytes (w.file) != original)
    return 5;
  const auto restored = paths.output / "restored";
  catalog_store::restore (w.file, restored);
  {
    catalog_store store (restored);
    if (!_new (store) || cases::read_bytes (w.file) != original)
      return 6;
  }

  // a failing step leaves the earlier version in place
  for (const char *bad : { "CREATE TABLE tags(id)", "DELETE FROM tags" })
    {
      _steps.push_back (bad);
      if (!_fails (*bad == 'C' ? SQLITE_ERROR : SQLITE_CORRUPT, "",
                   [&] { catalog_store store (w.file); })
          || cases::read_bytes (w.file) != original
          || cases::read_bytes (w.saved).empty ())
        return 7;
      _steps = _test_steps;
      if (!_old (w.saved))
        return 8;
      fs::remove (w.saved);
    }

  std::vector<std::string> schema;
  {
    catalog_store store (w.file), second (w.file);
    if (!_new (store) || !_new (second) || _edits (store) != edits)
      return 9;
    schema = _schema (store);
  }
  if (!_old (w.saved))
    return 10;
  const auto upgraded = cases::read_bytes (w.file);
  {
    catalog_store store (w.file);
    if (!_new (store))
      return 11;
  }
  if (cases::read_bytes (w.file) != upgraded || _databases (w.directory) != 2)
    return 12;
  {
    catalog_store fresh (paths.output / "fresh");
    if (!_version_is (fresh, _last) || _schema (fresh) != schema)
      return 13;
  }

  // a matching title in a version 8 catalog is no evidence of a transfer
  const workspace previous (paths.home / "previous");
  _steps.assign_range (released_steps ().first (8 - first_catalog));
  {
    catalog_store old (previous.file);
    if (!_version_is (old, 8) || _edits (old) != edits)
      return 24;
  }
  cases::run_raw (previous.file,
                  "INSERT INTO version_metadata VALUES"
                  "(1,'title','other.ppm-1970:01:01 00:01:57')");
  _steps.assign_range (released_steps ().first (9 - first_catalog));
  {
    catalog_store current (previous.file);
    if (!_version_is (current, 9) || _edits (current) != edits
        || !fs::exists (previous.file.string () + ".v8")
        || load_owned_revision (current, revision_id{ 2 }).root->stack.size ()
               != 3
        || read_facts (current, { 1 }).metadata.at ("title")
               != "other.ppm-1970:01:01 00:01:57"
        || statement (current, "SELECT 1 FROM camera_imports").step ())
      return 25;
  }
  _steps = _test_steps;

  // one step at a time gives the same catalog, and keeps the name of an
  // existing backup
  const workspace two (paths.home / "two");
  cases::write_bytes (two.saved, { 1 });
  _steps.pop_back ();
  {
    catalog_store store (two.file);
    if (!_version_is (store, _last - 1))
      return 14;
  }
  _steps = _test_steps;
  {
    catalog_store store (two.file);
    if (!_new (store) || _schema (store) != schema)
      return 15;
  }
  if (cases::read_bytes (two.saved).size () != 1
      || !_old (two.saved.string () + "-2")
      || !fs::exists (two.file.string () + ".v" + std::to_string (_last - 1)))
    return 16;

  // offline maintenance already owns the workspace
  const workspace kept (paths.home / "kept");
  collect_unreachable (kept.file, {});
  {
    catalog_store store (kept.file);
    if (!_new (store) || !_old (kept.saved))
      return 17;
  }

  // a portable document of the earlier version
  const auto portable = paths.output / "portable";
  cases::restore_dump (portable, "portable-5.sql");
  const auto sent = cases::read_bytes (portable);
  if (!_fails (SQLITE_READONLY, "import a portable document",
               [&] { catalog_store store (portable); }))
    return 18;
  {
    catalog_store store (w.file);
    edit_events events;
    const auto imported = import_portable (store, events, portable);
    if (load_revision (store, imported.head).root->stack.size () != 3)
      return 19;
  }
  if (cases::read_bytes (portable) != sent
      || fs::exists (portable.string () + ".v5"))
    return 20;

  // this build now meets a catalog and a document of a later one
  const auto later = cases::read_bytes (w.file);
  const auto document = paths.output / "later";
  {
    catalog_store store (w.file);
    export_portable (document, load_owned_revision (store, revision_id{ 2 }),
                     portable_originals::reference);
  }
  const auto sealed = cases::read_bytes (document);
  _steps.pop_back ();
  const auto newer = [] (auto action)
    { return _fails (SQLITE_NOTADB, "newer version", action); };
  const auto copy = paths.output / "copy";
  if (!newer ([&] { catalog_store store (w.file); })
      || !newer ([&] { catalog_store::read_only (w.file); })
      || !newer ([&] { catalog_store::maintenance (w.file); })
      || !newer ([&] { catalog_store::restore (w.file, copy); })
      || fs::exists (copy)
      || !newer ([&] { catalog_store::read_only (document); }))
    return 21;
  if (cases::read_bytes (w.file) != later
      || cases::read_bytes (document) != sealed
      || _databases (w.directory) != 2)
    return 22;

  // formats before version 5 were prototypes
  const workspace prototype (paths.home / "prototype");
  cases::run_raw (prototype.file, "PRAGMA user_version=4");
  if (!_fails (SQLITE_NOTADB, "unrecognized",
               [&] { catalog_store store (prototype.file); })
      || fs::exists (prototype.file.string () + ".v4"))
    return 23;
  return 0;
}

// the child dies at an interruption point, or whenever the parent decides
static int
_kill (const fs::path &file, int point, std::chrono::microseconds delay = {})
{
  const auto child = fork ();
  if (child < 0)
    throw std::runtime_error (
        "cannot run child"); // kill(-1) would reach every process of the user
  if (child == 0)
    {
      _interrupted = point;
      try
        {
          catalog_store store (file);
        }
      catch (...)
        {
          _exit (1);
        }
      _exit (0);
    }
  if (!point)
    {
      std::this_thread::sleep_for (delay);
      kill (child, SIGKILL);
    }
  int status;
  if (waitpid (child, &status, 0) != child)
    throw std::runtime_error ("cannot run child");
  return WIFSIGNALED (status) ? WTERMSIG (status) : WEXITSTATUS (status);
}

static int
_survive (const cases::profile &paths)
{
  const auto dir = paths.home / "killed";
  for (int point = 1; point <= 4; ++point)
    {
      const workspace w (dir);
      const auto original = cases::read_bytes (w.file);
      if (_kill (w.file, point) != SIGKILL)
        return 30;
      // the later points find the file partly rewritten
      if (point > 1
          && (cases::read_bytes (w.file) == original
              || !fs::exists (w.file.string () + "-journal")))
        return 31;
      if (!_old (w.saved))
        return 32;
      cases::run_raw (w.file, "SELECT count(*) FROM versions");
      if (cases::read_bytes (w.file) != original || !_old (w.file))
        return 33;
      catalog_store store (w.file);
      if (!_new (store))
        return 34;
    }

  const auto start = std::chrono::steady_clock::now ();
  {
    const workspace w (dir);
    if (_kill (w.file, 5))
      return 35;
  }
  const auto whole = std::chrono::duration_cast<std::chrono::microseconds> (
      std::chrono::steady_clock::now () - start);
  int before = 0, after = 0;
  constexpr int trials = 24;
  for (int i = 0; i < trials; ++i)
    {
      const workspace w (dir);
      const auto original = cases::read_bytes (w.file);
      _kill (w.file, 0, whole * i / trials);
      cases::run_raw (w.file, "SELECT count(*) FROM versions");
      if (cases::read_bytes (w.file) == original)
        {
          ++before;
          if (!_old (w.file))
            return 36;
        }
      else
        {
          ++after;
          if (!_old (w.saved))
            return 37;
        }
      catalog_store store (w.file);
      if (!_new (store))
        return 38;
    }
  std::printf ("%d trials ended before and %d after the upgrade\n", before,
               after);
  return 0;
}

int
main ()
{
  // use the build filesystem instead of a temporary RAM filesystem
  setenv ("TMPDIR", fs::current_path ().c_str (), 1);
  const cases::profile paths;
  sqlite3_auto_extension (reinterpret_cast<void (*) ()> (_add_functions));
  if (const int failed = _upgrade (paths))
    return failed;
  return _survive (paths);
}
