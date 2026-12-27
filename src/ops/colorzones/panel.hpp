/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/analysis.h"
#include "ui/libs/modulegroups.hpp"

namespace dt::ops
{
struct colorzones_services
{
  // unscaled L*, C*, hue in turns. edits use native input, readouts use
  // preview input. null cancels a reading, modifiers belong to the drag
  std::function<std::function<void ()> (
      instance_id, sample_extent, bool edit,
      std::function<void (const picker_values *, GdkModifierType)>)>
      pick{};
  // live readings in LCh after converting from each sample's own profile
  std::function<std::vector<picker_values> ()> live{};
  // the darkroom's hold action for forced pan and zoom
  std::function<bool ()> force_pan{};
};

panel_content colorzones_panel (const panel_context &, instance_id);
panel_content colorzones_panel (const panel_context &, instance_id,
                                colorzones_services);
}
