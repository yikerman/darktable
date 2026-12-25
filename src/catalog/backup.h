/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_store.h"

#include <chrono>
#include <optional>
#include <vector>

namespace dt
{
struct catalog_backup
{
  std::filesystem::path file;
  std::chrono::sys_seconds created;
};

// beside the catalog, newest first. copies made by an upgrade are not among them
std::vector<catalog_backup> list_backups(const std::filesystem::path &catalog);

// no copy is newer than the interval
bool backup_due(const std::filesystem::path &catalog, std::chrono::seconds interval);

// run on a worker, it opens its own connection. makes a verified copy if the
// newest is older than the interval, and only then deletes all but the newest
// `keep`. returns the new file. restore one with catalog_store::restore
std::optional<std::filesystem::path> back_up_catalog(const std::filesystem::path &catalog,
                                                     std::chrono::seconds interval, std::size_t keep);
}
