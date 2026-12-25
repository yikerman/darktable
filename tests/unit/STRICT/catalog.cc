/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/backup.h"
#include "catalog/retention.h"
#include "tests/unit/UPGRADE/stored.h"
#include "tests/unit/support/profile.h"

#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <iostream>
#include <source_location>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;
namespace fs = std::filesystem;

static void
check (bool ok, std::source_location at = std::source_location::current ())
{
  if (ok)
    return;
  std::cerr << "failed at line " << at.line () << '\n';
  std::exit (1);
}

static bool
_busy (auto open)
{
  try
    {
      open ();
    }
  catch (const catalog_error &e)
    {
      return e.code == SQLITE_BUSY;
    }
  return false;
}

static int
_wait (pid_t child)
{
  int status = 0;
  check (child > 0 && waitpid (child, &status, 0) == child);
  return status;
}

// in another process, which holds nothing
static bool
_busy_elsewhere (auto open)
{
  const auto child = fork ();
  if (!child)
    _exit (_busy (open));
  const int status = _wait (child);
  check (WIFEXITED (status));
  return WEXITSTATUS (status);
}

static void
_locks (const cases::profile &paths)
{
  const auto a = paths.output / "a.db", b = paths.output / "b.db",
             link = paths.home / "link.db";
  {
    catalog_store first (a), second (b);
  }
  fs::create_symlink (a, link);
  const auto maintain = [] (const fs::path &file)
    { return [=] { collect_unreachable (file, {}); }; };

  {
    // maintenance of one catalog needs that one, not its neighbors
    catalog_store open (a);
    check (!_busy (maintain (b)) && !_busy_elsewhere (maintain (b)));
    fs::current_path (paths.output);
    for (const auto &name :
         { a, link, fs::path ("a.db"), fs::path ("../output/./a.db") })
      check (_busy (maintain (name)) && _busy_elsewhere (maintain (name)));
  }
  {
    const auto alone = catalog_store::maintenance (link);
    check (_busy ([&] { catalog_store store (a); })
           && _busy_elsewhere ([&] { catalog_store store (a); }));
    check (_busy ([&] { catalog_store::read_only ("a.db"); })
           && !_busy ([&] { catalog_store store (b); }));
  }
  check (!_busy (maintain (a)));

  // a link to a catalog that its first opener creates
  const auto later = paths.output / "later.db",
             early = paths.home / "early.db";
  fs::create_symlink ("output/later.db", early);
  catalog_store created (early);
  check (fs::is_regular_file (later) && _busy (maintain (later)));
}

// neither the lock of the catalog nor one left by opening a backup counts as a
// backup
static void
_backups (const cases::profile &paths)
{
  const auto folder = paths.home / "kept", catalog = folder / "catalog.db";
  fs::create_directory (folder);
  const auto old = catalog.string () + ".backup-20200101T000000Z",
             recent = catalog.string () + ".backup-20200102T000000Z";
  catalog_store store (catalog);
  for (const auto &file : { old, recent })
    {
      store.backup (file);
      catalog_store::read_only (file);
      check (fs::exists (file + "-lock"));
    }
  check (list_backups (catalog).size () == 2);
  const auto latest = back_up_catalog (catalog, std::chrono::seconds (0), 2);
  const auto left = list_backups (catalog);
  check (latest && left.size () == 2 && left[0].file == *latest
         && left[1].file == recent && !fs::exists (old));
  check (fs::exists (catalog.string () + "-lock")
         && _busy_elsewhere ([&] { collect_unreachable (catalog, {}); }));
}

static void
_existing (const cases::profile &paths)
{
  const auto folder = paths.home / "typo", wrong = folder / "catalgo.db";
  fs::create_directory (folder);
  const auto missing = [] (auto open)
    {
      try
        {
          open ();
        }
      catch (const catalog_error &e)
        {
          return e.code == SQLITE_CANTOPEN;
        }
      return false;
    };
  check (missing ([&] { catalog_store::existing (wrong); })
         && missing ([&] { catalog_store::read_only (wrong); }));

  const auto run = [] (std::vector<std::string> words)
    {
      std::vector<char *> args;
      for (auto &word : words)
        args.push_back (word.data ());
      args.push_back (nullptr);
      posix_spawn_file_actions_t files;
      posix_spawn_file_actions_init (&files);
      posix_spawn_file_actions_addopen (&files, 0, "/dev/null", O_RDONLY, 0);
      pid_t child = 0;
      check (!posix_spawn (&child, args[0], &files, nullptr, args.data (),
                           environ));
      posix_spawn_file_actions_destroy (&files);
      const int status = _wait (child);
      return WIFEXITED (status) ? WEXITSTATUS (status) : -1;
    };
  check (run ({ DT_CLI_PATH, "--command", wrong, "list_styles" }) == 1);
  check (run ({ DT_MCP_PATH, "--catalog", wrong }) == 1);
  check (fs::is_empty (folder));

  const auto right = folder / "catalog.db";
  {
    catalog_store store (right);
  }
  check (run ({ DT_CLI_PATH, "--command", right, "list_styles" }) == 0);
  check (run ({ DT_MCP_PATH, "--catalog", right }) == 0
         && run ({ DT_MCP_PATH }) == 0);
}

// whether each connection still checked references when it was closed
static std::vector<bool> _checked;

static int
_observe (sqlite3 *db, char **, const void *)
{
  return sqlite3_trace_v2 (
      db, SQLITE_TRACE_CLOSE,
      [] (unsigned, void *, void *closing, void *)
        {
          int on = 0;
          sqlite3_db_config (static_cast<sqlite3 *> (closing),
                             SQLITE_DBCONFIG_ENABLE_FKEY, -1, &on);
          _checked.push_back (on);
          return 0;
        },
      nullptr);
}

static void
_upgrade (const cases::profile &paths)
{
  const auto file = paths.output / "old.db";
  cases::restore_dump (file, "catalog-5.sql");
  // the first statement of a step fails
  cases::run_raw (file, "ALTER TABLE locations ADD COLUMN folder TEXT");
  const auto before = cases::read_bytes (file);

  sqlite3_auto_extension (reinterpret_cast<void (*) ()> (_observe));
  bool failed = false;
  try
    {
      catalog_store store (file);
    }
  catch (const catalog_error &)
    {
      failed = true;
    }
  check (failed && !_checked.empty ()
         && std::ranges::all_of (_checked, std::identity ()));
  check (cases::read_bytes (file) == before);
  sqlite3_reset_auto_extension ();

  // and the lock is free again
  std::filesystem::copy_file (
      paths.output / "a.db", file,
      std::filesystem::copy_options::overwrite_existing);
  check (!_busy ([&] { catalog_store::maintenance (file); }));
}

// a broken contract ends the process and says why
static void
_missing_field (const cases::profile &paths)
{
  const auto log = paths.output / "log";
  const operation_values values{ "velvia", { { "strength", 25.f } } };
  check (values.get ("strength") == 25.f);
  for (const bool typed : { false, true })
    {
      const auto child = fork ();
      if (!child)
        {
          const rlimit none{};
          setrlimit (RLIMIT_CORE, &none);
          const int fd
              = open (log.c_str (), O_WRONLY | O_CREAT | O_TRUNC, 0600);
          if (fd < 0 || dup2 (fd, STDERR_FILENO) < 0)
            _exit (2);
          const bool read = typed ? values.get<std::int32_t> ("strength") > 0
                                  : values.get ("bias") > 0;
          _exit (read);
        }
      const int status = _wait (child);
      check (WIFSIGNALED (status)
             && (WTERMSIG (status) == SIGILL || WTERMSIG (status) == SIGTRAP));
      std::string text;
      std::getline (std::ifstream (log), text);
      check (text.ends_with (typed ? "no such operation field: strength"
                                   : "no such operation field: bias"));
    }
}

int
main ()
{
  const cases::profile paths;
  _locks (paths);
  _backups (paths);
  _existing (paths);
  _upgrade (paths);
  _missing_field (paths);
}
