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
  edit_result select (const snapshot &revision);
  bool undo ();
  bool redo ();

private:
  void append (snapshot next);

  session_id identity;
  std::vector<snapshot> history;
  std::size_t cursor = 0;
  std::uint64_t sequence = 0;
  std::optional<gesture> active;
  std::optional<snapshot> preview; // while a gesture is active
};
}
