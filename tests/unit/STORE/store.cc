/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/sql.h"
#include "core/identity.h"
#include "tests/unit/support/profile.h"

#include <array>
#include <filesystem>
#include <span>
#include <string_view>

using namespace dt;

static bool
_fails (int code, auto action)
{
  try
    {
      action ();
    }
  catch (const catalog_error &error)
    {
      return error.code == code;
    }
  return false;
}

static bool
_durable (catalog_store &store)
{
  statement settings (store, "SELECT * FROM pragma_journal_mode(), "
                             "pragma_synchronous(), pragma_foreign_keys()");
  return settings.step () && settings.text (0) == "delete"
         && settings.integer (1) == 3 && settings.integer (2) == 1;
}

static bool
_empty (catalog_store &store)
{
  return !statement (store,
                     "SELECT 1 FROM sources UNION ALL SELECT 1 FROM versions"
                     " UNION ALL SELECT 1 FROM revisions UNION ALL SELECT 1 "
                     "FROM assets")
              .step ();
}

static bool
_complete (catalog_store &store)
{
  statement data (
      store, "SELECT v.rating, a.payload, h.status, f.new_path FROM versions v"
             " JOIN revision_assets ra ON ra.revision=v.head"
             " JOIN assets a ON a.id=ra.asset"
             " JOIN style_assets sa ON sa.asset=a.id"
             " JOIN handoffs h ON h.revision=v.head"
             " JOIN file_intents f ON f.source=v.source");
  return data.step () && data.integer (0) == 4 && data.blob (1).size () == 3
         && data.blob (1)[2] == 7 && data.text (2) == "pending"
         && data.text (3) == "B" && !data.step ();
}

int
main ()
{
  const cases::profile paths;
  const auto backup = paths.output / "snapshot";
  const auto restored = paths.output / "restored";
  const source_id source{ { 1 } };
  const asset_id asset{ { 2 } };
  const std::array<std::uint8_t, 3> bytes{ 4, 0, 7 };
  int notifications = 0;

  {
    catalog_store first (paths.database), second (paths.database);
    if (!_durable (first) || !_durable (second))
      return 1;

    {
      statement row (first, "SELECT ?, ?, ?, ?, ?, ?", nullptr, 0.5,
                     std::string_view{}, std::string ("a\0b", 3),
                     std::span<const std::uint8_t>{}, std::int64_t{ 1 } << 40);
      if (!row.step () || !row.is_null (0) || row.real (1) != 0.5
          || row.is_null (2) || !row.text (2).empty ()
          || row.text (3) != std::string ("a\0b", 3) || row.is_null (4)
          || !row.blob (4).empty ()
          || row.integer (5) != std::int64_t{ 1 } << 40 || row.step ()
          || row.step ())
        return 21;
    }

    // a second writer cannot begin. readers cannot see uncommitted data
    {
      catalog_write tx (first);
      statement (tx, "INSERT INTO sources VALUES(?)", source.bytes).run ();
      if (!_fails (SQLITE_BUSY,
                   [&]
                     {
                       catalog_write other (second);
                       other.commit ();
                       ++notifications;
                     }))
        return 2;
      if (!_fails (SQLITE_BUSY, [&] { first.backup (backup); })
          || !_empty (second))
        return 3;
    }
    if (!_empty (first) || notifications)
      return 4;

    // swallowing a statement error must not allow an earlier write to commit
    {
      catalog_write tx (first);
      statement (tx, "INSERT INTO sources VALUES(?)", source.bytes).run ();
      if (!_fails (SQLITE_CONSTRAINT,
                   [&]
                     {
                       statement (tx, "INSERT INTO sources VALUES(?)",
                                  source.bytes)
                           .run ();
                     }))
        return 5;
      if (!_fails (SQLITE_ABORT,
                   [&]
                     {
                       tx.commit ();
                       ++notifications;
                     }))
        return 6;
    }
    if (!_empty (second) || notifications)
      return 7;

    if (!_fails (SQLITE_MISUSE,
                 [&]
                   {
                     catalog_write tx (first);
                     statement (tx, "INSERT INTO sources VALUES(?)").run ();
                   }))
      return 22;

    // the referenced payload is allowed to arrive last, but cannot be omitted
    auto save = [&] (bool supply_asset)
      {
        catalog_write tx (first);
        statement (tx, "INSERT INTO sources VALUES(?)", source.bytes).run ();
        statement (tx, "INSERT INTO revisions(source,edit) VALUES(?,?)",
                   source.bytes, bytes)
            .run ();
        statement (tx,
                   "INSERT INTO versions(source,head,rating) VALUES(?,1,4)",
                   source.bytes)
            .run ();
        statement (tx, "INSERT INTO revision_assets VALUES(1,?)", asset.bytes)
            .run ();
        statement (tx, "INSERT INTO styles(name,edit) VALUES(?,?)", "sunlit",
                   bytes)
            .run ();
        statement (tx, "INSERT INTO style_assets VALUES(1,?)", asset.bytes)
            .run ();
        statement (tx,
                   "INSERT INTO file_intents(source,kind,old_path,new_path) "
                   "VALUES(?,'move','A','B')",
                   source.bytes)
            .run ();
        statement (
            tx, "INSERT INTO handoffs VALUES('key','printer',?,1,'pending')",
            bytes)
            .run ();
        if (supply_asset)
          statement (tx, "INSERT INTO assets VALUES(?,?)", asset.bytes, bytes)
              .run ();
        tx.commit ();
        ++notifications;
      };
    if (!_fails (SQLITE_CONSTRAINT, [&] { save (false); }) || notifications
        || !_empty (second))
      return 8;
    save (true);
    if (notifications != 1 || !_complete (second))
      return 9;
    if (!_fails (SQLITE_CONSTRAINT,
                 [&]
                   {
                     catalog_write tx (first);
                     statement (tx, "INSERT INTO sources VALUES(zeroblob(32))")
                         .run ();
                     statement (tx, "INSERT INTO versions(source, head) "
                                    "VALUES(zeroblob(32),1)")
                         .run ();
                     tx.commit ();
                   }))
      return 23;
    second.backup (backup);

    // the second writer still expects revision 1. a failed head comparison
    // also rolls back the unreferenced revision it just inserted
    auto advance = [&] (catalog_store &store)
      {
        catalog_write tx (store);
        statement (tx, "INSERT INTO revisions(source,edit) VALUES(?,?)",
                   source.bytes, bytes)
            .run ();
        if (statement (tx,
                       "UPDATE versions SET head=last_insert_rowid()"
                       " WHERE id=1 AND head IS ? AND removed=0",
                       1)
                .run ()
            != 1)
          return false;
        tx.commit ();
        ++notifications;
        return true;
      };
    if (!advance (first) || advance (second) || notifications != 2)
      return 10;
    if (statement (first, "SELECT 1 FROM revisions WHERE id>2").step ())
      return 11;
    if (!_fails (SQLITE_MISUSE,
                 [&] { statement (first, "DELETE FROM versions").step (); }))
      return 12;
    if (!_fails (SQLITE_CONSTRAINT,
                 [&]
                   {
                     catalog_write tx (first);
                     statement (tx, "UPDATE revisions SET edit=x'00'").run ();
                   }))
      return 13;

    try
      {
        first.backup (backup);
        return 14;
      }
    catch (const std::system_error &e)
      {
        if (e.code () != std::errc::file_exists)
          throw;
      }
  }

  catalog_store reopened (paths.database);
  if (!_durable (reopened)
      || !statement (reopened, "SELECT 1 FROM versions WHERE head=2").step ())
    return 15;
  catalog_store::restore (backup, restored);
  catalog_store snapshot (restored);
  if (!_durable (snapshot) || !_complete (snapshot))
    return 16;

  // inject an inconsistent reference outside the store, as on a damaged
  // snapshot
  sqlite3 *raw;
  if (sqlite3_open (backup.c_str (), &raw) != SQLITE_OK)
    return 17;
  if (sqlite3_exec (raw, "PRAGMA foreign_keys=OFF; DELETE FROM assets",
                    nullptr, nullptr, nullptr)
      != SQLITE_OK)
    return 18;
  if (sqlite3_close (raw) != SQLITE_OK)
    return 19;
  const auto damaged = paths.output / "damaged";
  if (!_fails (SQLITE_CORRUPT,
               [&] { catalog_store::restore (backup, damaged); })
      || std::filesystem::exists (damaged))
    return 20;

  const auto foreign = paths.output / "other.db";
  if (sqlite3_open (foreign.c_str (), &raw) != SQLITE_OK)
    return 24;
  if (sqlite3_exec (raw, "CREATE TABLE unrelated(id)", nullptr, nullptr,
                    nullptr)
      != SQLITE_OK)
    return 25;
  if (sqlite3_close (raw) != SQLITE_OK)
    return 26;
  if (!_fails (SQLITE_NOTADB, [&] { catalog_store other (foreign); }))
    return 27;
}
