/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/photo_groups.h"
#include "catalog/catalog_schema/locations.h"
#include "catalog/catalog_schema/sql.h"

#include <algorithm>

namespace dt
{
std::set<version_id>
catalog_detail::group_members (catalog_store &store, std::int64_t group)
{
  std::set<version_id> members;
  statement rows (store, "SELECT id FROM versions WHERE photo_group=?", group);
  while (rows.step ())
    members.insert (version_id{ rows.integer (0) });
  return members;
}

// a change to one member can change the leader of all others
static facts_change
_arrange (catalog_write &tx, std::span<const version_id> targets,
          const std::function<void (catalog_write &,
                                    catalog_detail::record_scope &)> &action)
{
  catalog_detail::record_scope scope;
  for (const auto id : targets)
    {
      statement members (tx,
                         "SELECT m.id FROM versions v JOIN versions m ON "
                         "m.photo_group=v.photo_group WHERE v.id=?",
                         id.value);
      while (members.step ())
        scope.places.insert (version_id{ members.integer (0) });
      if (!scope.places.contains (id))
        throw std::invalid_argument ("version is unavailable");
    }
  return catalog_detail::observe (tx, scope, [&] { action (tx, scope); });
}

static facts_change
_arrange (catalog_store &store, edit_events &events,
          std::span<const version_id> targets,
          const std::function<void (catalog_write &,
                                    catalog_detail::record_scope &)> &action)
{
  catalog_write tx (store);
  const auto change = _arrange (tx, targets, action);
  catalog_detail::publish (tx, events, change);
  return change;
}

static facts_change
_group (catalog_store &store, edit_events &events,
        std::span<const version_id> targets, bool fresh)
{
  return _arrange (
      store, events, targets,
      [&] (catalog_write &tx, auto &)
        {
          if (fresh && !targets.empty ())
            statement (tx, "UPDATE versions SET photo_group=NULL WHERE id=?",
                       targets.front ().value)
                .run ();
          for (const auto id : targets)
            statement (tx,
                       "UPDATE versions SET photo_group=(SELECT photo_group "
                       "FROM versions WHERE id=?) WHERE id=?",
                       targets.front ().value, id.value)
                .run ();
        });
}

facts_change
group_versions (catalog_store &store, edit_events &events,
                std::span<const version_id> targets)
{
  return _group (store, events, targets, false);
}

bool
grouped (catalog_store &store, version_id id)
{
  return statement (store,
                    "SELECT 1 FROM versions v JOIN versions m ON "
                    "m.photo_group=v.photo_group"
                    " WHERE v.id=? AND m.id<>v.id",
                    id.value)
      .step ();
}

facts_change
group_selection (catalog_store &store, edit_events &events,
                 std::span<const version_id> targets,
                 std::optional<version_id> expanded)
{
  if (expanded)
    {
      std::vector<version_id> members{ *expanded };
      members.append_range (targets);
      return group_versions (store, events, members);
    }
  return _group (store, events, targets, true);
}

facts_change
ungroup_versions (catalog_store &store, edit_events &events,
                  std::span<const version_id> targets)
{
  return _arrange (
      store, events, targets,
      [&] (catalog_write &tx, auto &)
        {
          // the last one that stays behind already is alone
          for (const auto id : targets)
            statement (
                tx,
                "UPDATE versions SET photo_group=NULL WHERE id=?1 AND EXISTS"
                " (SELECT 1 FROM versions o WHERE "
                "o.photo_group=versions.photo_group AND o.id<>?1)",
                id.value)
                .run ();
        });
}

facts_change
lead_group (catalog_store &store, edit_events &events, version_id leader)
{
  return _arrange (store, events, { &leader, 1 },
                   [&] (catalog_write &tx, auto &)
                     {
                       statement (
                           tx,
                           "UPDATE photo_groups SET leader=?1 WHERE "
                           "id=(SELECT photo_group FROM versions WHERE id=?1)",
                           leader.value)
                           .run ();
                     });
}

// halving the interval keeps the keys of a long selection short
static void
_fill (std::span<std::string> keys, std::string_view previous,
       std::string_view next)
{
  if (keys.empty ())
    return;
  const auto middle = keys.size () / 2;
  keys[middle] = catalog_detail::order_key (previous, next);
  _fill (keys.first (middle), previous, keys[middle]);
  _fill (keys.subspan (middle + 1), keys[middle], next);
}

facts_change
move_versions (catalog_store &store, edit_events &events,
               std::span<const version_id> targets,
               std::optional<version_id> before)
{
  if (before && std::ranges::find (targets, *before) != targets.end ())
    throw std::invalid_argument ("cannot move a photograph before itself");
  return _arrange (
      store, events, targets,
      [&] (catalog_write &tx, auto &)
        {
          std::string previous, next;
          {
            statement bounds (
                tx,
                "SELECT coalesce(max(sequence),''),(SELECT sequence FROM "
                "versions WHERE id=?1 AND removed=0)"
                " FROM versions WHERE ?1=0 OR sequence<(SELECT sequence FROM "
                "versions WHERE id=?1)",
                before.value_or (version_id{}).value);
            bounds.step ();
            if (before && bounds.is_null (1))
              throw std::invalid_argument ("version is unavailable");
            previous = bounds.text (0);
            next = before ? bounds.text (1) : previous + "g";
          }
          std::vector<std::string> keys (targets.size ());
          _fill (keys, previous, next);
          for (std::size_t i = 0; i < keys.size (); ++i)
            statement (tx, "UPDATE versions SET position=? WHERE id=?",
                       keys[i], targets[i].value)
                .run ();
        });
}

facts_change
remove_versions (catalog_store &store, edit_events &events,
                 std::span<const version_id> targets)
{
  catalog_write tx (store);
  auto change = catalog_detail::remove_versions (tx, targets);
  catalog_detail::publish (tx, events, change);
  return change;
}

facts_change
catalog_detail::remove_versions (catalog_write &tx,
                                 std::span<const version_id> targets)
{
  return _arrange (tx, targets,
                   [&] (catalog_write &, auto &)
                     {
                       for (const auto id : targets)
                         catalog_detail::remove (tx, id);
                     });
}

facts_change
duplicate_versions (catalog_store &store, edit_events &events,
                    std::span<const version_id> targets, bool copy_edit)
{
  return _arrange (store, events, targets,
                   [&] (catalog_write &tx, auto &scope)
                     {
                       // undoing empties the copy as well, so it holds no tag
                       // that an earlier action created
                       for (const auto id : targets)
                         {
                           const auto copy
                               = catalog_detail::duplicate (tx, id, copy_edit);
                           scope.places.insert (copy);
                           scope.versions.insert (copy);
                         }
                     });
}
}
