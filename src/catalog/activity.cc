/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/activity.h"
#include "catalog/catalog_schema/sql.h"

namespace dt
{
photo_activity
read_activity (catalog_store &store, version_id id)
{
  statement row (store,
                 "SELECT imported,changed,exported,printed,edited FROM "
                 "version_history WHERE id=? AND removed=0",
                 id.value);
  if (!row.step ())
    throw std::invalid_argument ("version is unavailable");
  const auto time = [&] (int i)
    {
      return row.is_null (i)
                 ? std::nullopt
                 : std::optional (activity_time (
                       std::chrono::milliseconds (row.integer (i))));
    };
  return { time (0), time (1), time (2), time (3), row.integer (4) != 0 };
}

void
record_delivery (catalog_store &store, edit_events &events,
                 std::span<const version_id> versions, delivery kind)
{
  const auto now = std::chrono::floor<std::chrono::milliseconds> (
      std::chrono::system_clock::now ());
  catalog_change change;
  catalog_write tx (store);
  for (const auto id : versions)
    if (statement (
            tx,
            kind == delivery::exported
                ? "UPDATE versions SET exported=? WHERE id=? AND removed=0"
                : "UPDATE versions SET printed=? WHERE id=? AND removed=0",
            std::int64_t (now.time_since_epoch ().count ()), id.value)
            .run ())
      change.versions.push_back (id);
  tx.commit ();
  if (!change.versions.empty ())
    events.publish (std::move (change));
}

void
mark_initial (catalog_write &tx, version_id id, bool automatic)
{
  statement (tx, "UPDATE versions SET initial=head,changed=NULL WHERE id=?",
             id.value)
      .run ();
  if (automatic)
    statement (tx,
               "INSERT INTO recipe_origins(revision, initial, automatic) "
               "SELECT head, head, 1 FROM versions WHERE id=?",
               id.value)
        .run ();
}
}
