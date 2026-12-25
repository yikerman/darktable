/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "tests/unit/UPGRADE/sample.h"

#include <memory>
#include <sqlite3.h>

namespace dt::cases
{
// a database as another build would see it, without the catalog's checks
inline std::unique_ptr<sqlite3, decltype (&sqlite3_close)>
open_raw (const std::filesystem::path &path)
{
  sqlite3 *db;
  const int code = sqlite3_open (path.c_str (), &db);
  std::unique_ptr<sqlite3, decltype (&sqlite3_close)> result (db,
                                                              sqlite3_close);
  if (code)
    throw std::runtime_error ("cannot open " + path.string ());
  return result;
}

inline void
run_raw (const std::filesystem::path &path, const std::string &sql)
{
  const auto db = open_raw (path);
  if (sqlite3_exec (db.get (), sql.c_str (), nullptr, nullptr, nullptr))
    throw std::runtime_error (sqlite3_errmsg (db.get ()));
}

inline void
restore_dump (const std::filesystem::path &path, const char *name)
{
  const auto sql = read_bytes (std::filesystem::path (DT_FIXTURES) / name);
  run_raw (path, { sql.begin (), sql.end () });
}
}
