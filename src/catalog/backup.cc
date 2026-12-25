/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/backup.h"

#include <algorithm>
#include <charconv>
#include <format>

namespace dt
{
namespace fs = std::filesystem;
using namespace std::chrono;

// NAME.backup-YYYYMMDDThhmmssZ
static std::optional<sys_seconds>
_created (std::string_view stamp)
{
  if (stamp.size () != 16 || stamp[8] != 'T' || stamp[15] != 'Z')
    return {};
  const auto number = [&] (int at, int length)
    {
      int value = -1;
      const auto *end = stamp.data () + at + length;
      return std::from_chars (stamp.data () + at, end, value).ptr == end
                 ? value
                 : -1;
    };
  const year_month_day date{ year (number (0, 4)),
                             month (unsigned (number (4, 2))),
                             day (unsigned (number (6, 2))) };
  const int h = number (9, 2), m = number (11, 2), s = number (13, 2);
  if (!date.ok () || h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59)
    return {};
  return sys_days (date) + hours (h) + minutes (m) + seconds (s);
}

static fs::path
_directory (const fs::path &catalog)
{
  return fs::absolute (catalog).parent_path ();
}

std::vector<catalog_backup>
list_backups (const fs::path &catalog)
{
  std::vector<catalog_backup> backups;
  const auto prefix = catalog.filename ().native () + ".backup-";
  for (const auto &entry : fs::directory_iterator (_directory (catalog)))
    {
      const auto name = entry.path ().filename ().native ();
      if (!name.starts_with (prefix) || !entry.is_regular_file ())
        continue;
      if (const auto time
          = _created (std::string_view (name).substr (prefix.size ())))
        backups.push_back ({ entry.path (), *time });
    }
  std::ranges::sort (backups, std::ranges::greater{},
                     &catalog_backup::created);
  return backups;
}

// a process killed during a copy leaves its temporary file, whose name comes
// from catalog_store::backup. a recent one can belong to a running copy
static void
_discard_abandoned (const fs::path &directory)
{
  constexpr std::string_view prefix = ".darktable-";
  for (const auto &entry : fs::directory_iterator (directory))
    {
      const auto name = entry.path ().filename ().native ();
      if (!name.starts_with (prefix)
          || name.substr (0, name.find ("-journal")).size ()
                 != prefix.size () + 6)
        continue;
      std::error_code ec;
      if (entry.is_regular_file (ec)
          && entry.last_write_time (ec)
                 < fs::file_time_type::clock::now () - days (1)
          && !ec)
        fs::remove (entry.path (), ec);
    }
}

bool
backup_due (const fs::path &catalog, seconds interval)
{
  const auto existing = list_backups (catalog);
  const auto now = floor<seconds> (system_clock::now ());
  // a clock that was wrong once must not stop backups
  return existing.empty () || existing.front ().created > now
         || now - existing.front ().created >= interval;
}

std::optional<fs::path>
back_up_catalog (const fs::path &catalog, seconds interval, std::size_t keep)
{
  if (!keep)
    throw std::invalid_argument ("keep at least one backup");
  if (!backup_due (catalog, interval))
    return {};

  const auto now = floor<seconds> (system_clock::now ());
  const auto file = _directory (catalog)
                    / std::format ("{}.backup-{:%Y%m%dT%H%M%S}Z",
                                   catalog.filename ().native (), now);
  catalog_store::read_only (catalog).backup (file);
  auto backups = list_backups (catalog);
  std::erase_if (backups,
                 [&] (const catalog_backup &b) { return b.file == file; });
  for (std::size_t i = keep - 1; i < backups.size (); ++i)
    fs::remove (backups[i].file);
  _discard_abandoned (_directory (catalog));
  return file;
}
}
