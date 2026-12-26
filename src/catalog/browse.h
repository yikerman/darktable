/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "catalog/catalog_facts.h"

#include <functional>

namespace dt
{
enum class browse_sort
{
  imported,
  rating,
  custom
};
enum class browse_mode
{
  collection,
  editing
};
enum class selection_mode
{
  replace,
  toggle,
  extend
};

struct browse_query
{
  bool hide_rejected = false;
  int minimum_rating = 0;
  std::string tag{};
  std::optional<int> label{};
  std::int64_t region = 0; // a saved map region, 0 for any place
  browse_sort sort = browse_sort::imported;
  bool descending = false;
  bool group_sources = false;
};

struct browse_row
{
  version_id id;
  source_id source;
  std::optional<revision_id> head;
  int rating;
  bool rejected;
  std::size_t group_size = 1;
  bool expanded = false;
  std::string filename{};
  std::filesystem::path path{};
  std::set<int> labels{};
  std::int64_t group{};
  version_id leader{};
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

// pages and queued targets own their values. a recycled widget must compare
// its current binding with the completion's browse_cell, even within a page.
class browse_session
{
public:
  void refresh (catalog_store &store, browse_query query);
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
  bool step (int delta, browse_mode mode = browse_mode::collection);
  bool activate (browse_cell cell);
  bool hover (std::optional<browse_cell> cell);
  std::optional<version_id>
  hovering () const
  {
    return hovered;
  }
  bool expand (browse_cell cell, bool expanded);
  bool select (browse_cell cell, selection_mode mode = selection_mode::replace,
               browse_mode context = browse_mode::collection);
  const std::set<version_id> &
  selection () const
  {
    return selected;
  }
  void clear_selection ();
  // a saved edit changes neither membership nor order
  void revise (version_id id, revision_id head);
  // one observer of the collection, selection and anchor, but not of hovering
  void
  observe (std::function<void ()> changed)
  {
    notify = std::move (changed);
  }

  // a direct mark addresses only its row and any collapsed members
  browse_targets target (browse_cell cell) const;

  // hovering an unselected image targets only that row. without a selection
  // or hover the keyboard anchor supplies the current version.
  browse_targets freeze (bool include_group = true,
                         bool use_hover = true) const;

private:
  void project (std::vector<browse_row> rows, bool grouped);
  browse_targets targets (std::optional<version_id> single,
                          bool include_group) const;

  browse_query query;
  std::uint64_t serial = 0;
  std::vector<browse_row> ordered;
  std::vector<std::size_t> visible;
  std::map<version_id, std::size_t> positions;
  std::set<std::int64_t> expanded;
  std::set<version_id> selected;
  std::optional<version_id> active, pivot, hovered;
  std::function<void ()> notify;
};
}
