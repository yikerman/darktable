/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/collection_query.h"

#include <functional>
#include <utility>

namespace dt
{
enum class browse_mode
{
  collection,
  editing
};
enum class selection_set
{
  all,
  none,
  invert,
  film_roll,
  untouched
};
enum class selection_mode
{
  replace,
  toggle,
  extend
};

struct browse_cell
{
  std::uint64_t generation;
  version_id id;
  bool operator== (const browse_cell &) const = default;
};

struct browse_page
{
  std::uint64_t generation;
  std::size_t offset;
  std::vector<browse_row> rows;
  browse_cell
  cell (std::size_t index) const
  {
    return { generation, rows.at (index).id };
  }
};

struct browse_targets
{
  std::uint64_t generation;
  std::vector<version_id> versions;
};

class browse_session;

namespace catalog_detail
{
class saved_selection
{
public:
  explicit saved_selection (catalog_store &store);
  void restore (browse_session &browse) const;
  void save (const std::set<version_id> &selected) const;

private:
  std::filesystem::path file;
  std::pair<std::uintmax_t, std::uintmax_t> identity;
  std::string original;
};
}

// pages and queued targets own their values. a recycled widget must compare
// its current binding with the completion's browse_cell, even within a page.
class browse_session
{
public:
  void
  use_edits (edit_reader read)
  {
    reader = read;
  }
  void refresh (catalog_store &store, browse_query query);
  void accept (browse_query next, std::vector<browse_row> rows,
               std::optional<version_id> anchor = {},
               browse_mode mode = browse_mode::collection);
  std::optional<version_id> edit_target () const;
  void
  leave_editor ()
  {
    filtered.reset ();
  }
  bool back (catalog_store &store, std::size_t index = 0);
  struct visit
  {
    browse_query query;
    std::optional<version_id> anchor;
  };
  std::span<const visit>
  history () const
  {
    return recent;
  }
  void restore_history (std::vector<visit> visits);
  void
  refresh (catalog_store &store)
  {
    refresh (store, query);
  }
  const browse_query &
  filter () const
  {
    return query;
  }
  std::size_t
  size () const
  {
    return visible.size ();
  }
  std::uint64_t
  generation () const
  {
    return serial;
  }
  // expanding a group invalidates page bindings but leaves a pending query
  // valid
  std::uint64_t
  query_revision () const
  {
    return revision;
  }
  browse_page page (std::size_t offset, std::size_t count) const;
  bool current (browse_cell cell) const;

  std::optional<version_id>
  anchor () const
  {
    return active;
  }
  std::optional<std::size_t> position (version_id id) const;
  std::string filename (version_id id) const;
  bool focus (browse_cell cell);
  // a known catalog version, even if the current collection hides it
  void focus_edit (version_id id, std::string filename = {});
  bool step (int delta, browse_mode mode = browse_mode::collection);
  bool activate (browse_cell cell);
  bool hover (std::optional<browse_cell> cell);
  std::optional<version_id>
  hovering () const
  {
    return hovered;
  }
  bool expand (browse_cell cell, bool expanded,
               browse_mode mode = browse_mode::collection);
  bool select (browse_cell cell, selection_mode mode = selection_mode::replace,
               browse_mode context = browse_mode::collection);
  const std::set<version_id> &
  selection () const
  {
    return selected;
  }
  void select (selection_set which);
  void clear_selection ();
  void revise (version_id id, revision_id head, bool edited);
  // one observer of the collection, selection and anchor, but not of hovering
  void
  observe (std::function<void ()> changed)
  {
    notify = std::move (changed);
  }

  void
  observe_hover (std::function<void ()> changed)
  {
    pointer = std::move (changed);
  }

  browse_targets target (browse_cell cell, bool include_group = true) const;

  // hovering an unselected image targets only that row. without a selection
  // or hover the keyboard anchor supplies the current version.
  browse_targets freeze (bool include_group = true,
                         bool use_hover = true) const;

private:
  friend class catalog_detail::saved_selection;
  browse_targets targets (std::optional<version_id> single,
                          bool include_group) const;
  void project (std::vector<browse_row> rows, bool grouped,
                std::optional<version_id> anchor = {},
                browse_mode mode = browse_mode::collection);

  // the last visible row of a filtered edit is the next image's slot
  struct former_row
  {
    version_id id;
    std::size_t slot;
    std::string name;
  };
  std::optional<former_row> filtered;

  edit_reader reader = nullptr;
  std::vector<visit> recent;
  browse_query query;
  std::uint64_t serial = 0, revision = 0;
  std::vector<browse_row> ordered;
  std::vector<std::size_t> visible;
  std::map<version_id, std::size_t> positions;
  std::set<std::int64_t> expanded;
  std::set<version_id> selected;
  std::optional<version_id> active, pivot, hovered;
  std::function<void ()> notify, pointer;
};
}
