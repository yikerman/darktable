/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/colorharmonizer/palette.h"
#include "ui/libs/modulegroups.hpp"

namespace dt::ops
{
struct harmony_panel_services
{
  // writing the overlay preserves its width and does not emit a user change
  std::function<harmony_guide ()> read_guide{};
  std::function<void (harmony_guide)> write_guide{};
  // sync preserves the split view and selects RYB. import opens the full scope
  std::function<void (bool syncing)> reveal_scope{};
  // the host reports module focus, including its initial state, and delivers
  // user guide changes only. the return value disconnects both callbacks
  std::function<std::function<void ()> (
      instance_id, std::function<void (bool)>,
      std::function<void (const harmony_guide &)>)>
      watch_scope{};
  // chroma-weighted working UCS histogram of the complete pre-instance preview
  // for the supplied snapshot. deliver on the main thread, nullopt on failure
  std::function<void (instance_id, edit_session::snapshot,
                      std::function<void (std::optional<harmony_histogram>)>)>
      read_histogram{};
};

panel_content colorharmonizer_panel (const panel_context &context,
                                     instance_id id);
panel_content colorharmonizer_panel (const panel_context &context,
                                     instance_id id,
                                     harmony_panel_services services);
}
