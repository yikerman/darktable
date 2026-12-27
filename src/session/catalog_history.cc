/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/catalog_history.hpp"
#include "catalog/photo_groups.h"
#include <algorithm>
#include <ranges>

namespace dt
{
retained_work
catalog_history::retained () const
{
  retained_work result;
  for (const auto &item : entries)
    std::visit (
        [&]<typename T> (const T &change)
          {
            if constexpr (!std::same_as<T, geo::region_change>)
              result.keep (change);
          },
        item);
  return result;
}

void
catalog_history::forget (std::span<const version_id> retired)
{
  const std::set<version_id> gone (retired.begin (), retired.end ());
  std::map<std::int64_t, std::set<version_id>> groups;
  for (auto &item : entries)
    if (auto *facts = std::get_if<facts_change> (&item))
      {
        std::erase_if (facts->versions, [&] (const auto &p)
                         { return gone.contains (p.first); });
        std::erase_if (facts->places, [&] (const auto &p)
                         { return gone.contains (p.first); });
        for (const auto &[id, delta] : facts->places)
          for (const auto *place : { &delta.before, &delta.after })
            if (*place && gone.contains ((*place)->leader))
              groups.try_emplace ((*place)->group);
      }
    else if (auto *edit = std::get_if<style_change> (&item))
      std::erase_if (edit->updates, [&] (const auto &change)
                       { return gone.contains (change.before.id); });

  // apply the left_group trigger's succession rule at each end of a
  // change. a group can have different members at each point in history
  for (auto &[group, members] : groups)
    members = catalog_detail::group_members (store, group);
  const auto project = [&] (auto sequence, auto current, auto next)
    {
      auto membership = groups;
      for (auto &item : sequence)
        if (auto *facts = std::get_if<facts_change> (&item))
          {
            const auto update = [&] (auto side)
              {
                for (auto &[id, delta] : facts->places)
                  if (auto &p = delta.*side;
                      p && membership.contains (p->group))
                    membership.at (p->group).insert (id);
                for (auto &[id, delta] : facts->places)
                  if (auto &p = delta.*side; p && gone.contains (p->leader))
                    p->leader = *membership.at (p->group).begin ();
              };
            update (current);
            for (auto &[id, delta] : facts->places)
              if (auto &p = delta.*current;
                  p && membership.contains (p->group))
                membership.at (p->group).erase (id);
            update (next);
            std::erase_if (facts->places, [] (const auto &p)
                             { return p.second.before == p.second.after; });
          }
    };
  if (!groups.empty ())
    {
      using place = facts_change::delta<std::optional<version_place>>;
      project (std::span (entries).first (cursor) | std::views::reverse,
               &place::after, &place::before);
      project (std::span (entries).subspan (cursor), &place::before,
               &place::after);
    }
  const auto empty = [] (const entry &item)
    {
      if (const auto *facts = std::get_if<facts_change> (&item))
        return facts->empty ();
      if (const auto *edit = std::get_if<style_change> (&item))
        return edit->updates.empty ();
      return false;
    };
  cursor -= std::ranges::count_if (std::span (entries).first (cursor), empty);
  std::erase_if (entries, empty);
}

void
catalog_history::append (entry change)
{
  entries.erase (entries.begin () + cursor, entries.end ());
  entries.push_back (std::move (change));
  ++cursor;
}

void
catalog_history::record (facts_change change)
{
  if (!change.empty ())
    append (std::move (change));
}

void
catalog_history::record (style_change change)
{
  if (!change.updates.empty ())
    append (std::move (change));
}

void
catalog_history::record (geo::region_change change)
{
  if (change.before != change.after)
    append (std::move (change));
}

bool
catalog_history::restore (const entry &item, bool forward)
{
  return std::visit (
      [&]<typename T> (const T &change)
        {
          if constexpr (std::same_as<T, facts_change>)
            return undo_facts (store, events,
                               forward ? inverse (change) : change);
          else if constexpr (std::same_as<T, style_change>)
            return forward ? redo_style (store, events, change)
                           : undo_style (store, events, change);
          else
            return geo::restore_region (store, events, change, forward);
        },
      item);
}

bool
catalog_history::undo ()
{
  if (!can_undo ())
    return true;
  if (!restore (entries[cursor - 1], false))
    return false;
  --cursor;
  return true;
}

bool
catalog_history::redo ()
{
  if (!can_redo ())
    return true;
  if (!restore (entries[cursor], true))
    return false;
  ++cursor;
  return true;
}
}
