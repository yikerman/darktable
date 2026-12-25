/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/identity.h"

#include <deque>
#include <functional>
#include <memory>
#include <variant>
#include <vector>

namespace dt
{
struct edit;

struct live_edit
{
  session_id session;
  std::shared_ptr<const edit> root;
  std::vector<instance_id> affected;
};

struct saved_edit
{
  version_id version;
  revision_id revision;
};

struct catalog_change
{
  std::vector<version_id> versions;
};

using edit_event = std::variant<live_edit, saved_edit, catalog_change>;

// confined to the owner thread. publish after releasing the writer or session
// lock. dropping a subscription detaches it even during delivery of the
// current event.
class edit_events
{
  using listener = std::function<void (const edit_event &)>;
  std::vector<std::weak_ptr<const listener>> listeners;
  std::deque<edit_event> pending;

public:
  using subscription = std::shared_ptr<const listener>;
  [[nodiscard]] subscription subscribe (listener receive);
  void publish (edit_event event);
  // a change requested by a receiver must wait until every receiver has seen
  // this one
  bool
  publishing () const
  {
    return !pending.empty ();
  }
};
}
