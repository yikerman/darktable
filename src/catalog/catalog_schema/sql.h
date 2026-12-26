/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_store.h"

#include <cstdint>
#include <initializer_list>
#include <span>
#include <sqlite3.h>
#include <string>
#include <string_view>
#include <variant>

namespace dt
{
// private to the catalog implementation. parameters are copied on bind,
// column views last until the next step or statement destruction
class statement
{
  using bytes = std::span<const std::uint8_t>;

public:
  using value = std::variant<std::nullptr_t, std::int64_t, double,
                             std::string_view, bytes>;

  statement (catalog_store &store, const char *sql,
             std::span<const value> args)
      : statement (store, nullptr, sql, args)
  {
  }

  template <class... Args>
  statement (catalog_store &store, const char *sql, const Args &...args)
      : statement (store, static_cast<catalog_write *> (nullptr), sql,
                   std::initializer_list<value>{ args... })
  {
  }

  template <class... Args>
  statement (catalog_write &tx, const char *sql, const Args &...args)
      : statement (tx.store, &tx, sql, std::initializer_list<value>{ args... })
  {
  }

  statement (const statement &) = delete;
  bool step ();
  std::int64_t run ();
  bool
  is_null (int i) const
  {
    return sqlite3_column_type (stmt.get (), i) == SQLITE_NULL;
  }
  std::int64_t
  integer (int i) const
  {
    return sqlite3_column_int64 (stmt.get (), i);
  }
  double
  real (int i) const
  {
    return sqlite3_column_double (stmt.get (), i);
  }
  std::string text (int i) const;
  bytes blob (int i) const;

private:
  statement (catalog_store &store, catalog_write *writer, const char *sql,
             std::span<const value> args);
  std::unique_ptr<sqlite3_stmt, decltype (&sqlite3_finalize)> stmt{
    nullptr, sqlite3_finalize
  };
  catalog_write *writer;
  bool done = false;
};
}
