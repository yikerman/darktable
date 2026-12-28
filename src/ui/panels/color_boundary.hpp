/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/work_queue.h"
#include "session/edit_switch.h"

#include <gtk/gtk.h>

namespace dt
{
namespace files
{
class profile_library;
}
struct decoded_image;

// the colors at both ends of a document. they are no step of its stack, so
// their panels have a fixed place, and nothing to move, mask or disable
struct color_document
{
  std::shared_ptr<bound_image> image;
  std::shared_ptr<const decoded_image> original;
  work_queue &workers;
  bool allow_lab_output = false;
  std::shared_ptr<files::profile_library> installed{};

  // one step in the history. throws std::invalid_argument with the reason if
  // the colors or a profile do not fit, and leaves the edit alone
  void change (color_change colors,
               const std::map<asset_id, pinned_asset> &profiles = {}) const;
};

struct color_controls
{
  GtkWidget *widget;
  std::function<void ()> unbind;
  std::function<void (bool reset)> refresh;
};

struct color_panel
{
  const char *name; // of its icon and its presets
  const char *label;
  color_controls (*build) (const color_document &);
  color_change (*defaults) (const input_traits &);
};

extern const color_panel input_colors, output_colors;
// the panel for what differs, null if the colors are the same
const color_panel *changed_colors (const edit &before, const edit &after);
}
