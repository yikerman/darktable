/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/browse.h"
#include "catalog/catalog_schema/sql.h"
#include "catalog/map_regions.h"

#include <algorithm>
#include <atomic>
#include <utility>

namespace dt
{
void
browse_session::refresh (catalog_store &store, browse_query next)
{
  if (next.minimum_rating < 0 || next.minimum_rating > 5
      || (next.label && (*next.label < 0 || *next.label > 4)))
    throw std::invalid_argument ("invalid collection filter");

  std::string sql
      = "SELECT id,source,head,rating,rejected,"
        " (SELECT path FROM locations WHERE source=v.source ORDER "
        "BY offline,path LIMIT 1),"
        "(SELECT sum(1 << label) FROM version_labels WHERE version=v.id),"
        "photo_group,(SELECT leader FROM photo_groups WHERE id=v.photo_group)"
        " FROM versions v"
        " WHERE removed=0 AND (?1=0 OR rejected=0) AND rating>=?2"
        " AND (?3='' OR EXISTS(SELECT 1 FROM version_tags JOIN "
        "tags ON tag=tags.id"
        " WHERE version=v.id AND name=?3))"
        " AND (?4=-1 OR EXISTS(SELECT 1 FROM version_labels WHERE "
        "version=v.id AND label=?4))"
        " AND (?5=0 OR id IN (SELECT value FROM json_each(?6)))"
        " ORDER BY ";
  if (next.sort == browse_sort::rating)
    sql += next.descending ? "rating DESC," : "rating,";
  if (next.sort == browse_sort::custom)
    sql += next.descending ? "sequence DESC," : "sequence,";
  sql += next.descending ? "id DESC" : "id";

  std::string within = "[";
  if (next.region)
    for (const auto id : geo::photos_within (store, next.region))
      within += (within.size () > 1 ? "," : "") + std::to_string (id.value);
  statement result (store, sql.c_str (), int (next.hide_rejected),
                    next.minimum_rating, next.tag, next.label.value_or (-1),
                    next.region, within + "]");
  std::vector<browse_row> rows;
  while (result.step ())
    {
      browse_row row{ { result.integer (0) },
                      {},
                      {},
                      int (result.integer (3)),
                      bool (result.integer (4)) };
      std::ranges::copy (result.blob (1), row.source.bytes.begin ());
      if (!result.is_null (2))
        row.head = revision_id{ result.integer (2) };
      row.path = result.text (5);
      row.filename = row.path.filename ();
      for (int i = 0; i < 5; ++i)
        if (result.integer (6) & (1 << i))
          row.labels.insert (i);
      row.group = result.integer (7);
      row.leader = { result.integer (8) };
      rows.push_back (std::move (row));
    }
  project (std::move (rows), next.group_sources);
  query = std::move (next);
}

void
browse_session::project (std::vector<browse_row> rows, bool grouped)
{
  std::vector<std::size_t> display;
  std::map<version_id, std::size_t> index;
  struct membership
  {
    version_id representative;
    std::size_t size = 0;
  };
  std::map<std::int64_t, membership> groups;
  for (const auto &row : rows)
    {
      auto &g = groups.try_emplace (row.group, row.id).first->second;
      ++g.size;
      // a filtered leader yields to the closest id, preferring the newer
      // one in a tie (common/collection.c:281-290)
      const auto rank = [&] (version_id id)
        {
          const auto delta = id.value - row.leader.value;
          return std::pair{ std::abs (delta), delta < 0 };
        };
      if (rank (row.id) < rank (g.representative))
        g.representative = row.id;
    }
  for (std::size_t i = 0; i < rows.size (); ++i)
    {
      auto &row = rows[i];
      const auto &g = groups.at (row.group);
      row.group_size = g.size;
      row.expanded = grouped && expanded.contains (row.group);
      if (grouped && !row.expanded && row.id != g.representative)
        continue;
      index.emplace (row.id, display.size ());
      display.push_back (i);
    }
  if (grouped)
    for (const auto &row : rows)
      if (!row.expanded && row.group_size > 1)
        index.emplace (row.id,
                       index.at (groups.at (row.group).representative));

  // if several rows disappear together their old positions are meaningless.
  // prefer the next surviving identity, then the preceding one at the end.
  if (active)
    {
      const auto here = visible.begin () + positions.at (*active);
      const auto kept
          = [&] (std::size_t row) { return index.contains (ordered[row].id); };
      const auto forward = std::find_if (here, visible.end (), kept);
      if (forward != visible.end ())
        active = ordered[*forward].id;
      else
        {
          const auto back = std::find_if (std::make_reverse_iterator (here),
                                          visible.rend (), kept);
          active = back == visible.rend () ? std::nullopt
                                           : std::optional (ordered[*back].id);
        }
    }
  if (!display.empty ())
    active = rows[display[active ? index.at (*active) : 0]].id;

  static std::atomic<std::uint64_t> generations{ 1 };
  serial = generations.fetch_add (1, std::memory_order_relaxed);
  ordered = std::move (rows);
  visible = std::move (display);
  positions = std::move (index);
  hovered.reset ();
  std::erase_if (selected, [&] (version_id id) { return !position (id); });
  if (pivot && !position (*pivot))
    pivot.reset ();
  if (notify)
    notify ();
}

void
browse_session::revise (version_id id, revision_id head)
{
  const auto row = std::ranges::find (ordered, id, &browse_row::id);
  if (row != ordered.end ())
    row->head = head;
}

browse_page
browse_session::page (std::size_t offset, std::size_t count) const
{
  browse_page result{ serial, offset, {} };
  if (offset >= size ())
    return result;
  const auto length = std::min (count, size () - offset);
  result.rows.reserve (length);
  for (std::size_t i = 0; i < length; ++i)
    result.rows.push_back (ordered[visible[offset + i]]);
  return result;
}

std::optional<std::size_t>
browse_session::position (version_id id) const
{
  const auto it = positions.find (id);
  if (it == positions.end () || ordered[visible[it->second]].id != id)
    return {};
  return it->second;
}

std::string
browse_session::filename (version_id id) const
{
  if (const auto i = position (id))
    return ordered[visible[*i]].filename;
  const auto row = std::ranges::find (ordered, id, &browse_row::id);
  return row == ordered.end () ? std::string{} : row->filename;
}

bool
browse_session::current (browse_cell cell) const
{
  return cell.generation == serial && position (cell.id).has_value ();
}

bool
browse_session::focus (browse_cell cell)
{
  if (!current (cell))
    return false;
  if (active == cell.id)
    return true;
  active = cell.id;
  if (notify)
    notify ();
  return true;
}

bool
browse_session::step (int delta, browse_mode mode)
{
  if (!active)
    return false;
  auto next = static_cast<std::int64_t> (positions.at (*active)) + delta;
  if (next < 0 || std::size_t (next) >= size ())
    {
      if (mode == browse_mode::collection)
        return false;
      next = delta < 0 ? size () - 1 : 0;
    }
  const browse_cell cell{ serial, ordered[visible[next]].id };
  if (mode == browse_mode::editing && selected.size () == 1
      && selected.contains (*active))
    return activate (cell);
  return focus (cell);
}

bool
browse_session::activate (browse_cell cell)
{
  if (!current (cell))
    return false;
  selected.insert (cell.id);
  if (*active != cell.id)
    selected.erase (*active);
  active = pivot = cell.id;
  if (notify)
    notify ();
  return true;
}

bool
browse_session::hover (std::optional<browse_cell> cell)
{
  if (cell && !current (*cell))
    return false;
  hovered = cell ? std::optional (cell->id) : std::nullopt;
  return true;
}

bool
browse_session::expand (browse_cell cell, bool open)
{
  if (!query.group_sources || !current (cell))
    return false;
  const auto &row = ordered[visible[positions.at (cell.id)]];
  if (row.expanded == open)
    return true;
  if (open)
    expanded.insert (row.group);
  else
    expanded.erase (row.group);
  project (ordered, true);
  return true;
}

bool
browse_session::select (browse_cell cell, selection_mode mode,
                        browse_mode context)
{
  if (!current (cell))
    return false;
  const bool editing = context == browse_mode::editing;
  if (mode == selection_mode::toggle)
    {
      if (selected.erase (cell.id))
        pivot.reset ();
      else
        {
          selected.insert (cell.id);
          pivot = cell.id;
        }
    }
  else if (mode == selection_mode::extend && !selected.empty ())
    {
      // only an explicit pivot stays fixed across successive ranges
      const auto start
          = pivot ? *pivot
                  : std::ranges::max (selected, {}, [&] (version_id id)
                                        { return positions.at (id); });
      const auto [first, last]
          = std::minmax (positions.at (start), positions.at (cell.id));
      selected.clear ();
      for (auto i = first; i <= last; ++i)
        selected.insert (ordered[visible[i]].id);
    }
  else
    {
      selected = { cell.id };
      if (editing && mode == selection_mode::replace)
        selected.insert (*active);
      pivot = cell.id;
    }
  if (!editing)
    active = cell.id;
  if (notify)
    notify ();
  return true;
}

void
browse_session::clear_selection ()
{
  selected.clear ();
  pivot.reset ();
  if (notify)
    notify ();
}

browse_targets
browse_session::target (browse_cell cell) const
{
  return current (cell) ? targets (cell.id, true)
                        : browse_targets{ serial, {} };
}

browse_targets
browse_session::freeze (bool include_group, bool use_hover) const
{
  const auto single = use_hover && hovered && !selected.contains (*hovered)
                          ? hovered
                      : selected.empty () ? active
                                          : std::nullopt;
  return targets (single, include_group);
}

browse_targets
browse_session::targets (std::optional<version_id> single,
                         bool include_group) const
{
  browse_targets result{ serial, {} };
  if (single && (!include_group || !query.group_sources))
    return { serial, { *single } };
  for (const auto &row : ordered)
    {
      const auto leader = ordered[visible[positions.at (row.id)]].id;
      if (!include_group && leader != row.id)
        continue;
      if (single ? *single == leader : selected.contains (leader))
        result.versions.push_back (row.id);
    }
  return result;
}
}
