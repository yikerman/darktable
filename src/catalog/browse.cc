/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/browse.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <stdexcept>
#include <sys/stat.h>
#include <system_error>
#include <utility>

namespace dt
{
namespace catalog_detail
{
static std::pair<std::uintmax_t, std::uintmax_t>
_identity (const std::filesystem::path &path)
{
  struct stat info{};
  if (lstat (path.c_str (), &info))
    throw std::system_error (errno, std::generic_category ());
  return { info.st_dev, info.st_ino };
}

saved_selection::saved_selection (catalog_store &store)
    : file (store.file ()), identity (_identity (file)),
      original (saved_settings (store, "browse")["selection"])
{
}

void
saved_selection::restore (browse_session &browse) const
{
  std::set<version_id> selected;
  const auto end = original.data () + original.size ();
  version_id previous{};
  for (auto cursor = original.data (); cursor != end;)
    {
      version_id id{};
      const auto [next, error] = std::from_chars (cursor, end, id.value);
      if (error != std::errc{} || next == end || *next != ' '
          || id <= previous)
        throw std::invalid_argument ("invalid saved selection");
      if (browse.position (id))
        selected.insert (selected.end (), id);
      previous = id;
      cursor = next + 1;
    }

  if (selected.empty ())
    return;
  // the first visible selection is active, without a Shift pivot
  browse.active = std::ranges::min (selected, {}, [&] (version_id id)
                                      { return browse.positions.at (id); });
  browse.selected = std::move (selected);
  if (browse.notify)
    browse.notify ();
}

void
saved_selection::save (const std::set<version_id> &selected) const
{
  std::string text;
  for (const auto id : selected)
    text += std::to_string (id.value) + ' ';
  if (text == original)
    return;

  // the file may have been replaced or another window may have saved
  if (_identity (file) != identity)
    throw std::runtime_error ("catalog replaced");
  auto store = catalog_store::existing (file);
  catalog_write tx (store);
  const saved_selection current (store);
  if (current.identity != identity)
    throw std::runtime_error ("catalog replaced");
  if (current.original == text)
    return;
  if (current.original != original)
    throw std::runtime_error ("catalog selection changed");
  save_setting (tx, "browse", "selection",
                text.empty () ? std::nullopt
                              : std::optional (std::move (text)));
  tx.commit ();
}
}

void
browse_session::refresh (catalog_store &store, browse_query next)
{
  auto rows = collect (store, next, reader);
  accept (std::move (next), std::move (rows));
}

void
browse_session::accept (browse_query next, std::vector<browse_row> rows,
                        std::optional<version_id> anchor, browse_mode mode)
{
  if (serial && next != query)
    {
      std::erase_if (recent, [&] (const visit &v)
                       { return v.query == query || v.query == next; });
      recent.insert (recent.begin (), { query, active });
      if (recent.size () > 50)
        recent.pop_back ();
    }
  ++revision;
  query = std::move (next);
  project (std::move (rows), query.group_sources, anchor, mode);
}

void
browse_session::restore_history (std::vector<visit> visits)
{
  recent = std::move (visits);
}

bool
browse_session::back (catalog_store &store, std::size_t index)
{
  if (index >= recent.size ())
    return false;
  const auto entry = recent[index];
  auto rows = collect (store, entry.query, reader);
  recent.erase (recent.begin (), recent.begin () + index + 1);
  ++revision;
  query = entry.query;
  project (std::move (rows), query.group_sources, entry.anchor);
  return true;
}

void
browse_session::project (std::vector<browse_row> rows, bool grouped,
                         std::optional<version_id> anchor, browse_mode mode)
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

  if (mode == browse_mode::editing && !anchor)
    {
      const auto edit = edit_target ();
      if (edit
          && (!index.contains (*edit)
              || rows[display[index.at (*edit)]].id != *edit))
        {
          if (!filtered)
            filtered
                = former_row{ *edit, positions.at (*edit), filename (*edit) };
        }
      else if (filtered)
        {
          anchor = filtered->id;
          filtered.reset ();
        }
    }
  else
    filtered.reset ();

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
  if (anchor && index.contains (*anchor))
    active = anchor;
  if (!display.empty ())
    active = rows[display[active ? index.at (*active) : 0]].id;

  static std::atomic<std::uint64_t> generations{ 1 };
  serial = generations.fetch_add (1, std::memory_order_relaxed);
  ordered = std::move (rows);
  visible = std::move (display);
  positions = std::move (index);
  std::erase_if (selected, [&] (version_id id) { return !position (id); });
  if (pivot && !position (*pivot))
    pivot.reset ();
  hover ({});
  if (notify)
    notify ();
}

void
browse_session::revise (version_id id, revision_id head, bool edited)
{
  const auto row = std::ranges::find (ordered, id, &browse_row::id);
  if (row != ordered.end ())
    {
      row->head = head;
      row->edited = edited;
    }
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

std::optional<version_id>
browse_session::edit_target () const
{
  return filtered ? std::optional (filtered->id) : active;
}

std::string
browse_session::filename (version_id id) const
{
  if (const auto i = position (id))
    return ordered[visible[*i]].filename;
  const auto row = std::ranges::find (ordered, id, &browse_row::id);
  if (row != ordered.end ())
    return row->filename;
  return filtered && filtered->id == id ? filtered->name : std::string{};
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
  if (!filtered && active == cell.id)
    return true;
  filtered.reset ();
  active = cell.id;
  if (notify)
    notify ();
  return true;
}

void
browse_session::focus_edit (version_id id, std::string name)
{
  if (edit_target () == id || focus ({ serial, id }))
    return;
  // keep the filmstrip and the next step anchored at the last visible row
  const auto slot = filtered ? filtered->slot
                    : active ? positions.at (*active)
                             : 0;
  filtered = former_row{ id, slot, std::move (name) };
  if (notify)
    notify ();
}

bool
browse_session::step (int delta, browse_mode mode)
{
  if (!active)
    return false;
  const bool detached = mode == browse_mode::editing && filtered;
  const auto at = detached ? filtered->slot : positions.at (*active);
  auto next = static_cast<std::int64_t> (at) + delta - (detached && delta > 0);
  if (next < 0 || std::size_t (next) >= size ())
    {
      if (mode == browse_mode::collection)
        return false;
      next = delta < 0 ? size () - 1 : 0;
    }
  const browse_cell cell{ serial, ordered[visible[next]].id };
  if (mode == browse_mode::editing && !filtered && selected.size () == 1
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
  if (!filtered && *active != cell.id)
    selected.erase (*active);
  filtered.reset ();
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
  const auto next = cell ? std::optional (cell->id) : std::nullopt;
  if (std::exchange (hovered, next) != next && pointer)
    pointer ();
  return true;
}

bool
browse_session::expand (browse_cell cell, bool open, browse_mode mode)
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
  project (ordered, true, {}, mode);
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
      if (editing && !filtered && mode == selection_mode::replace)
        selected.insert (*active);
      pivot = cell.id;
    }
  if (!editing)
    {
      filtered.reset ();
      active = cell.id;
    }
  if (notify)
    notify ();
  return true;
}

void
browse_session::clear_selection ()
{
  select (selection_set::none);
}

void
browse_session::select (selection_set which)
{
  std::set<version_id> result;
  std::set<std::filesystem::path> folders;
  if (which == selection_set::film_roll)
    for (auto id : selected)
      folders.insert (ordered[visible[positions.at (id)]].path.parent_path ());
  for (auto index : visible)
    {
      const auto &row = ordered[index];
      const bool keep
          = which == selection_set::all
            || (which == selection_set::invert && !selected.contains (row.id))
            || (which == selection_set::film_roll
                && folders.contains (row.path.parent_path ()))
            || (which == selection_set::untouched && !row.edited);
      if (keep)
        result.insert (row.id);
    }
  selected = std::move (result);
  pivot.reset ();
  if (notify)
    notify ();
}

browse_targets
browse_session::target (browse_cell cell, bool include_group) const
{
  return current (cell) ? targets (cell.id, include_group)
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
