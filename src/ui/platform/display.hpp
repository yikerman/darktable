/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/display.hpp"

#include <variant>

namespace dt::platform
{
struct managed
{
  double headroom = 1;
  std::optional<display_gamut> gamut{};
};

using monitor_icc = std::optional<bound_target>;
using observation = std::variant<monitor_icc, managed>;
using report = std::function<void (observation)>;

// owns the subscription for one mapped surface. refresh after a move or
// topology change. releasing it retires all pending replies.
using observer = std::move_only_function<void (display_profile_source)>;
observer observe (GdkSurface *surface, report publish);

// monitor files and color services may block. a new lookup, or unmapping
// the window, cancels publication even when the system call cannot stop.
class lookup
{
  struct cancel
  {
    void operator() (GCancellable *ticket) const noexcept;
  };
  std::unique_ptr<GCancellable, cancel> ticket;

public:
  void start (std::move_only_function<observation (GCancellable *)> read,
              report publish);
};

monitor_icc monitor_profile (pinned_asset bytes);
}
