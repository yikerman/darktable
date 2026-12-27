/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/retention.h"
#include "tests/unit/RECORDS/state.h"
#include "tests/unit/UPGRADE/stored.h"

#include <array>
#include <csignal>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;
using cases::check;
namespace fs = std::filesystem;

static int
_attempt (std::string_view action, const fs::path &file)
{
  try
    {
      if (action == "collect")
        collect_unreachable (file, {});
      else if (action == "read")
        catalog_store::read_only (file);
      else if (action == "create")
        {
          const catalog_store created (file);
        }
      else if (action == "write")
        {
          auto store = catalog_store::existing (file);
          catalog_write tx (store);
          tx.commit ();
        }
      else
        {
          check (action == "interrupt");
          auto store = catalog_store::maintenance (file);
          catalog_write tx (store);
          statement (tx, "DELETE FROM revisions").run ();
          raise (SIGKILL);
        }
      return SQLITE_OK;
    }
  catch (const catalog_error &e)
    {
      return e.code;
    }
}

static int
_run (char *program, std::string action, std::string file)
{
  std::array<char *, 4> args{ program, action.data (), file.data (), nullptr };
  pid_t child;
  check (
      !posix_spawn (&child, program, nullptr, nullptr, args.data (), environ));
  int status;
  check (waitpid (child, &status, 0) == child);
  if (WIFSIGNALED (status))
    return -WTERMSIG (status);
  check (WIFEXITED (status));
  return WEXITSTATUS (status);
}

int
main (int argc, char **argv)
{
  if (argc == 3)
    return _attempt (argv[1], argv[2]);
  const cases::profile paths;
  const auto file = paths.output / "目录 𐍈 é.db";
  const auto link = paths.home / "symlink";
  const auto alias = paths.home / "hardlink";
  const auto lock = file.string () + "-lock";
  const auto copy = paths.output / "copy";
  const auto sidecar = copy.string () + "-lock";
  fs::create_directory_symlink ("output", paths.home / "folder");
  fs::create_symlink ("folder" / file.filename (), link);
  const auto run = [&] (std::string action, const fs::path &path)
    { return _run (argv[0], action, path.string ()); };

  {
    catalog_store held (link);
    check (fs::equivalent (file, held.file ()));
    check (run ("collect", file) == SQLITE_BUSY);
    check (run ("collect", fs::relative (file)) == SQLITE_BUSY);
    check (run ("collect", link) == SQLITE_BUSY);
    check (run ("read", file) == SQLITE_OK);
    check (run ("create", link) == SQLITE_OK);
    {
      catalog_write tx (held);
      statement (tx, "INSERT INTO sources VALUES(zeroblob(32))").run ();
      statement (
          tx, "INSERT INTO revisions(source,edit) VALUES(zeroblob(32),x'01')")
          .run ();
      tx.commit ();
    }

    // closing another catalog's lock must never release SQLite's
    // process-wide record locks on this one
    held.backup (copy);
    {
      catalog_write tx (held);
      catalog_store::read_only (link);
      check (run ("read", link) == SQLITE_OK);
      fs::create_symlink (file, sidecar);
      const int symlink = _attempt ("read", copy);
      fs::remove (sidecar);
      fs::create_hard_link (file, sidecar);
      const int hardlink = _attempt ("read", copy);
      fs::remove (sidecar);
      check (run ("write", file) == SQLITE_BUSY);
      check (symlink == SQLITE_CANTOPEN && hardlink == SQLITE_CANTOPEN);
    }

    // only an open editor remembers this revision as an undo target
    fs::create_hard_link (file, alias);
    check (run ("collect", alias) == SQLITE_CANTOPEN);
    check (run ("read", alias) == SQLITE_CANTOPEN);
    check (run ("write", file) == SQLITE_CANTOPEN);
    check (run ("create", alias) == SQLITE_CANTOPEN);
    fs::remove (alias);
    check (statement (held, "SELECT 1 FROM revisions").step ());
  }
  {
    const auto reader = catalog_store::read_only (file);
    check (run ("read", link) == SQLITE_OK);
    check (run ("write", link) == SQLITE_OK);
    check (run ("collect", link) == SQLITE_BUSY);
  }
  {
    const auto alone = catalog_store::maintenance (file);
    check (run ("read", link) == SQLITE_BUSY);
    check (run ("create", link) == SQLITE_BUSY);
    check (run ("write", file) == SQLITE_BUSY);
    check (run ("collect", file) == SQLITE_BUSY);
    if (geteuid () != 0)
      {
        const auto old = fs::status (lock).permissions ();
        fs::permissions (lock, fs::perms::none);
        check (run ("read", file) == SQLITE_CANTOPEN);
        fs::permissions (lock, old);
      }
    fs::create_hard_link (file, alias);
    check (run ("read", alias) == SQLITE_CANTOPEN);
    fs::remove (alias);
  }
  fs::create_hard_link (lock, sidecar);
  check (run ("read", copy) == SQLITE_CANTOPEN);
  fs::remove (sidecar);
  fs::create_directory (sidecar);
  check (run ("read", copy) == SQLITE_CANTOPEN);
  fs::remove (sidecar);
  check (mkfifo (sidecar.c_str (), 0600) == 0);
  check (run ("read", copy) == SQLITE_CANTOPEN);
  fs::remove (sidecar);
  fs::create_hard_link (copy, alias);
  catalog_store::restore (alias, paths.home / "restored");
  check (!fs::exists (alias.string () + "-lock"));
  fs::remove (alias);
  if (geteuid () != 0)
    {
      const auto perms = fs::status (paths.output).permissions ();
      fs::permissions (paths.output,
                       fs::perms::owner_read | fs::perms::owner_exec);
      const auto with_lock = run ("read", file);
      const auto without_lock = run ("read", copy);
      catalog_store::snapshot (copy);
      fs::permissions (paths.output, perms);
      check (with_lock == SQLITE_OK && without_lock == SQLITE_CANTOPEN);
    }
  {
    catalog_store collision (sidecar);
    catalog_write tx (collision);
    check (_attempt ("read", copy) == SQLITE_CANTOPEN);
    check (run ("write", sidecar) == SQLITE_BUSY);
  }
  check (run ("interrupt", file) == -SIGKILL);
  {
    auto store = catalog_store::existing (file);
    check (statement (store, "SELECT 1 FROM revisions").step ());
  }
  retained_work undo;
  undo.revisions.insert (revision_id{ 1 });
  check (collect_unreachable (file, undo).revisions == 0);
  check (run ("collect", link) == SQLITE_OK);
  auto store = catalog_store::read_only (file);
  check (!statement (store, "SELECT 1 FROM revisions").step ());

  // a reader of an older schema holds the lock even after upgrading its copy
  const auto &old = paths.database;
  const auto saved = old.string () + ".v5";
  cases::restore_dump (old, "catalog-5.sql");
  {
    const auto reader = catalog_store::read_only (old);
    check (reader.file ().empty ());
    check (run ("write", old) == SQLITE_BUSY && !fs::exists (saved));
  }
  check (run ("write", old) == SQLITE_OK && fs::exists (saved));
}
