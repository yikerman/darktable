/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_order.h"
#include <memory>
#include <span>

namespace dt
{
struct gesture
{
  session_id session;
  instance_id instance;
  std::uint64_t sequence;
  bool operator== (const gesture &) const = default;
};

enum class edit_result
{
  rejected,
  unchanged,
  changed
};

enum class history_edit
{
  compress,
  truncate
};

struct reset_origin
{
  valid_edit root;
  bool automatic;
  bool operator== (const reset_origin &) const = default;
};

// only the editor thread advances history. jobs keep a snapshot by value.
class edit_session
{
public:
  using snapshot = valid_edit;

  explicit edit_session (snapshot initial);
  edit_session (const edit_session &) = delete;
  session_id
  id () const
  {
    return identity;
  }
  snapshot
  current () const
  {
    return active ? *preview : history[cursor];
  }
  snapshot
  accepted () const
  {
    return history[cursor];
  }
  std::optional<gesture>
  dragging () const
  {
    return active;
  }

  // a dormant control owns a reserved identity but no history row
  [[nodiscard]] std::expected<instance_id, edit_error> next_instance () const;
  [[nodiscard]] std::expected<instance_id, edit_error>
  prepare (settings initial);
  void discard (instance_id id);
  const instance *control (instance_id id) const;
  [[nodiscard]] edit_change with_instance (instance_id id) const;

  // bind before the first change. every reachable history row then fits this
  // source
  void bind_frame (source_geometry original);
  const std::optional<source_geometry> &
  frame () const
  {
    return source;
  }
  std::function<void (const char *)> rejected_frame{};

  void initialize (snapshot initial);
  edit_result apply (snapshot next);
  std::optional<gesture> begin (instance_id instance);
  edit_result update (gesture token, snapshot next);
  edit_result finish (gesture token);
  edit_result cancel (gesture token);
  std::span<const snapshot>
  revisions () const
  {
    return history;
  }
  std::size_t
  selected () const
  {
    return cursor;
  }
  // a compressed row describes its own gesture, even if the preceding row
  // now belongs to a different operation
  snapshot
  before (std::size_t row) const
  {
    return row <= previous.size () ? previous[row - 1] : history[row - 1];
  }
  edit_result select (const snapshot &revision,
                      std::optional<std::size_t> row = {});
  edit_result reshape (history_edit change);
  edit_result reset_history (reset_origin initial);
  std::optional<reset_origin>
  initial_after_reset () const
  {
    if (automatic)
      return reset_origin{ history.front (), *automatic };
    return {};
  }
  bool
  untouched () const
  {
    return !active && history.size () == 1 && changes.empty ();
  }
  bool undo ();
  bool redo ();

private:
  bool admits (const snapshot &next) const;
  std::optional<source_geometry> source{};
  void branch ();
  void append (snapshot next);
  struct checkpoint
  {
    std::vector<snapshot> history, previous;
    std::size_t cursor, at;
    std::optional<bool> automatic;
  };
  edit_result replace_history (checkpoint next);
  void exchange (checkpoint &other);
  std::vector<checkpoint> changes;
  std::size_t applied = 0;

  session_id identity;
  std::vector<snapshot> history, previous;
  // only an explicit discard makes the first row the new catalog baseline
  std::optional<bool> automatic;
  std::size_t cursor = 0;
  std::uint64_t sequence = 0;
  std::optional<gesture> active;
  std::map<instance_id, instance> dormant;
  std::optional<snapshot> preview; // while a gesture is active
};
}
