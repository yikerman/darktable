/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/backup.h"
#include "tests/unit/RECORDS/state.h"

#include <csignal>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

using namespace dt;
using namespace std::chrono_literals;
using cases::check;
namespace fs = std::filesystem;

static std::string
_bytes (const fs::path &file)
{
  std::ifstream input (file, std::ios::binary);
  return { std::istreambuf_iterator<char> (input), {} };
}

static void
_mark (const fs::path &file)
{
  std::ofstream (file) << "diagnostic marker";
  fs::last_write_time (file, fs::file_time_type::clock::now () - 48h);
}

static void
_siblings (const cases::profile &paths)
{
  const auto &home = paths.home;
  const auto a = home / ".darktable-abcdef";
  const auto b = home / ".darktable-abcdeg-journal-photo.tif";
  const auto journal = home / ".darktable-abcdef-journal";
  const auto link = home / ".darktable-123456";
  const auto other = home / ".darktable-xyzxyz";
  const auto directory = home / ".darktable-copy-123456";
  fs::create_directory (directory);
  fs::permissions (directory, fs::perms::owner_all);
  const auto entries = { a,
                         b,
                         journal,
                         directory / "owner",
                         directory / "snapshot",
                         directory / "snapshot-journal" };
  for (const auto &file : entries)
    _mark (file);
  fs::create_symlink (a, link);
  {
    const catalog_store store (other);
  }
  const auto original = _bytes (other);
  fs::last_write_time (other, fs::file_time_type::clock::now () - 48h);
  check (back_up_catalog (paths.database, 0s, 1).has_value ());
  for (const auto &file : entries)
    check (_bytes (file) == "diagnostic marker");
  check (fs::is_symlink (link) && fs::read_symlink (link) == a);
  check (_bytes (other) == original);
}

// pause after SQLite opens the private copy, with no dependence on timing
static int
_pause (sqlite3 *, char **, const void *) noexcept
{
  raise (SIGSTOP);
  return SQLITE_OK;
}

static void
_interrupted (const cases::profile &paths)
{
  const auto target = paths.output / "restored";
  const auto child = fork ();
  check (child >= 0);
  if (!child)
    {
      auto source = catalog_store::read_only (paths.database);
      sqlite3_auto_extension (reinterpret_cast<void (*) ()> (_pause));
      source.backup (target);
      _exit (1);
    }
  int status = 0;
  check (waitpid (child, &status, WUNTRACED) == child && WIFSTOPPED (status));
  const auto stage = fs::directory_iterator (paths.output)->path ();
  fs::last_write_time (stage, fs::file_time_type::clock::now () - 48h);
  const auto first = paths.output / "first";
  catalog_store::read_only (paths.database).backup (first);
  const bool live = fs::exists (stage / "snapshot");
  check (kill (child, SIGKILL) == 0 && waitpid (child, &status, 0) == child
         && WIFSIGNALED (status));
  check (live && !fs::exists (target));
  catalog_store::restore (first, target);
  check (!fs::exists (stage));
  catalog_store::existing (target);
}

static void
_collisions (const cases::profile &paths)
{
  const auto target = paths.output / "existing";
  const auto marker = paths.output / "photo";
  _mark (marker);
  for (const auto *suffix : { "", "-journal", "-wal", "-shm" })
    {
      const auto link = target.string () + suffix;
      fs::create_symlink (marker, link);
      bool refused = false;
      try
        {
          catalog_store::restore (paths.database, target);
        }
      catch (const std::system_error &e)
        {
          refused = e.code () == std::errc::file_exists;
        }
      check (refused && fs::is_symlink (link)
             && _bytes (marker) == "diagnostic marker");
      fs::remove (link);
      check (!fs::exists (target));
    }
}

static void
_no_directory_read (const cases::profile &paths)
{
  if (geteuid () == 0)
    return;
  const auto target = paths.output / "unpublished";
  fs::permissions (paths.output,
                   fs::perms::owner_write | fs::perms::owner_exec);
  bool refused = false;
  try
    {
      catalog_store::restore (paths.database, target);
    }
  catch (const std::system_error &e)
    {
      refused = e.code () == std::errc::permission_denied;
    }
  fs::permissions (paths.output, fs::perms::owner_all);
  check (refused && !fs::exists (target));
}

static void
_rotation (const fs::path &catalog)
{
  const catalog_store source (catalog);
  const auto named = [&] (const char *stamp)
    { return fs::path (catalog.string () + ".backup-" + stamp); };
  const auto copy = named ("20200101T000000Z");
  const auto marker = named ("20200102T000000Z");
  const auto link = named ("20200103T000000Z");
  const auto held = named ("20200104T000000Z");
  const auto alias = named ("20200105T000000Z");
  const auto malformed = named ("-0010106T000000Z");
  source.backup (copy);
  _mark (marker);
  fs::create_symlink (catalog, link);
  const catalog_store in_use (held);
  const catalog_store other (catalog.parent_path () / "other.db");
  fs::create_hard_link (other.file (), alias);
  source.backup (malformed);
  const auto current = back_up_catalog (catalog, 0s, 1);
  check (current && fs::is_regular_file (*current) && !fs::exists (copy));
  check (_bytes (marker) == "diagnostic marker");
  check (fs::is_symlink (link) && fs::read_symlink (link) == catalog);
  check (fs::exists (held) && fs::equivalent (alias, other.file ()));
  check (fs::is_regular_file (malformed));
}

int
main ()
{
  const cases::profile paths;
  _rotation (paths.home / "rotate.db");
  {
    const catalog_store store (paths.database);
  }
  _siblings (paths);
  _interrupted (paths);
  _collisions (paths);
  _no_directory_read (paths);
}
