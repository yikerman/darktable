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
  for (std::size_t i = 0; i < stamp.size (); ++i)
    if (i != 8 && i != 15 && (stamp[i] < '0' || stamp[i] > '9'))
      return {};
  const auto number = [&] (int at, int length)
    {
      int value = 0;
      std::from_chars (stamp.data () + at, stamp.data () + at + length, value);
      return value;
    };
  const year_month_day date{ year (number (0, 4)),
                             month (unsigned (number (4, 2))),
                             day (unsigned (number (6, 2))) };
  const int h = number (9, 2), m = number (11, 2), s = number (13, 2);
  if (!date.ok () || h > 23 || m > 59 || s > 59)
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
      if (!name.starts_with (prefix)
          || !fs::is_regular_file (entry.symlink_status ()))
        continue;
      if (const auto time
          = _created (std::string_view (name).substr (prefix.size ())))
        backups.push_back ({ entry.path (), *time });
    }
  std::ranges::sort (backups, std::ranges::greater{},
                     &catalog_backup::created);
  return backups;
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

// a published backup has a reserved name, but may have since been
// opened as a workspace. never upgrade or remove a live catalog
static void
_expire (const fs::path &file)
{
  std::error_code ec;
  if (!fs::is_regular_file (fs::symlink_status (file, ec))
      || fs::hard_link_count (file, ec) != 1)
    return;
  try
    {
      const auto backup = catalog_store::snapshot (file);
      if (fs::exists (file.string () + "-lock"))
        {
          // an older catalog was upgraded in memory by snapshot()
          if (backup.file ().empty ())
            return;
          const auto guard = catalog_store::maintenance (file);
          fs::remove (file);
        }
      else
        fs::remove (file);
    }
  catch (const catalog_error &)
    {
      // an unrecognized, damaged or busy file is never ours to discard
    }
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
    _expire (backups[i].file);
  return file;
}
}
