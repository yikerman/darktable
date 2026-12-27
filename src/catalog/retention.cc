/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/retention.h"
#include "catalog/catalog_schema/sql.h"

namespace dt
{
void
retained_work::keep (const revision_resources &resources)
{
  for (const auto &[id, image] : resources.revisions)
    revisions.insert (id);
  for (const auto &[id, asset] : resources.assets)
    assets.insert (id);
}

void
retained_work::keep (const style_change &undo)
{
  for (const auto &item : undo.updates)
    {
      if (item.before.head)
        revisions.insert (*item.before.head);
      revisions.insert (item.after);
      if (item.initial && item.initial->before)
        revisions.insert (*item.initial->before);
    }
}

void
retained_work::keep (const facts_change &undo)
{
  for (const auto &[id, unused] : undo.places)
    versions.insert (id);
}

reclaimed
collect_unreachable (const std::filesystem::path &catalog,
                     const retained_work &live)
{
  auto store = catalog_store::maintenance (catalog);
  catalog_write tx (store);
  statement (tx, "CREATE TEMP TABLE keep_revision(id INTEGER PRIMARY KEY)")
      .run ();
  statement (tx, "CREATE TEMP TABLE keep_asset(id BLOB PRIMARY KEY)").run ();
  statement (tx, "CREATE TEMP TABLE keep_version(id INTEGER PRIMARY KEY)")
      .run ();
  for (auto id : live.versions)
    statement (tx, "INSERT INTO keep_version VALUES(?)", id.value).run ();
  const auto versions
      = statement (tx, "DELETE FROM versions WHERE removed=1"
                       " AND id NOT IN (SELECT id FROM keep_version)")
            .run ();
  for (auto id : live.revisions)
    statement (tx, "INSERT INTO keep_revision VALUES(?)", id.value).run ();
  for (const auto &id : live.assets)
    statement (tx, "INSERT INTO keep_asset VALUES(?)", id.bytes).run ();

  statement (tx,
             "INSERT OR IGNORE INTO keep_revision"
             " SELECT head FROM versions WHERE head IS NOT NULL"
             " UNION SELECT initial FROM versions WHERE initial IS NOT NULL"
             " UNION SELECT target FROM style_refs"
             " UNION SELECT revision FROM handoffs WHERE revision IS NOT NULL")
      .run ();
  statement (
      tx,
      "WITH RECURSIVE reachable(id) AS ("
      " SELECT id FROM keep_revision"
      " UNION SELECT target FROM revision_refs JOIN reachable ON revision=id)"
      " INSERT OR IGNORE INTO keep_revision SELECT id FROM reachable")
      .run ();

  // embedded originals may be the only copy left. removal of the last
  // version never authorizes deleting that original.
  statement (
      tx,
      "INSERT OR IGNORE INTO keep_asset"
      " SELECT asset FROM revision_assets JOIN keep_revision ON revision=id"
      " UNION SELECT asset FROM style_assets"
      " UNION SELECT source FROM embedded_originals")
      .run ();
  const auto revisions = statement (tx, "DELETE FROM revisions WHERE id NOT IN"
                                        " (SELECT id FROM keep_revision)")
                             .run ();
  const auto assets
      = statement (
            tx,
            "DELETE FROM assets WHERE id NOT IN (SELECT id FROM keep_asset)")
            .run ();
  tx.commit ();
  return { revisions, assets, versions };
}
}
