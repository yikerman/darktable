/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <filesystem>
#include <memory>
#include <stdexcept>

struct sqlite3;

namespace dt
{
struct catalog_error : std::runtime_error
{
  catalog_error (int code, const char *message)
      : std::runtime_error (message), code (code)
  {
  }
  bool busy () const; // another process or connection holds it
  int code;
};

// one connection per owner thread. backups and restores require a fresh
// destination
class catalog_store
{
public:
  // creates the catalog if there is none. a catalog of an earlier version is
  // upgraded in place, next to a backup named after its version. this needs
  // the catalog to itself. a user who did not ask for a new catalog gets
  // existing()
  explicit catalog_store (const std::filesystem::path &file);
  static catalog_store
  existing (const std::filesystem::path &file)
  {
    return catalog_store (file, access::existing);
  }
  catalog_store (const catalog_store &) = delete;
  // the file is never changed. an earlier version is read from an upgraded
  // private copy
  static catalog_store
  read_only (const std::filesystem::path &file)
  {
    return catalog_store (file, access::read_only);
  }
  static catalog_store
  maintenance (const std::filesystem::path &file)
  {
    return catalog_store (file, access::exclusive);
  }
  // reads a finished file that nothing writes, such as a backup or a portable
  // document
  static catalog_store
  snapshot (const std::filesystem::path &file)
  {
    return catalog_store (file, access::snapshot);
  }
  // to open another connection on another thread
  std::filesystem::path file () const;
  void backup (const std::filesystem::path &destination) const;
  static void restore (const std::filesystem::path &snapshot,
                       const std::filesystem::path &destination);

private:
  friend class catalog_write;
  friend class statement;
  struct workspace_lock;
  struct unchecked_references;
  enum class access
  {
    create,
    existing,
    exclusive,
    read_only,
    snapshot
  };
  catalog_store (const std::filesystem::path &file, access mode);
  catalog_store (std::shared_ptr<workspace_lock> workspace,
                 const std::filesystem::path &file, int flags);
  void upgrade ();
  std::shared_ptr<workspace_lock> workspace;
  sqlite3 *connection () const;
  struct closer
  {
    void operator() (sqlite3 *) const;
  };
  std::unique_ptr<sqlite3, closer> db;
};

// compose writes by passing this owner to each operation. publish the result
// only after commit returns. any other exit discards the whole change
class catalog_write
{
public:
  explicit catalog_write (catalog_store &store);
  catalog_write (const catalog_write &) = delete;
  ~catalog_write ();
  void commit ();

private:
  friend class statement;
  void rollback () noexcept;
  void require_active () const;

  catalog_store &store;
  bool active = true;
};
}
