/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ui/gui/settings.hpp"
#include <glib/gi18n.h>

namespace dt::masks
{
enum class placement
{
  embedded,
  utility,
  canvas
};
inline const setting<int> position{
  "plugins/darkroom/blend",
  "masks_panel_position",
  N_ ("mask panel position"),
  0,
  0,
  2,
  { { 0, N_ ("embedded within each module") },
    { 1, N_ ("utility module, left panel") },
    { 2, N_ ("separate panel, beside the canvas") } }
};
inline const setting<bool> scroll_down{
  "masks", "masks_scroll_down_increases",
  N_ ("scroll down to increase mask parameters"), false
};
inline const setting<bool> side{ "plugins/darkroom/blend",
                                 "masks_panel_side_right",
                                 N_ ("dock to the right"), true };
inline const setting<bool> folded{ "plugins/darkroom/blend",
                                   "masks_panel_collapsed",
                                   N_ ("collapse the mask panel"), false };
inline const setting<bool> always{
  "plugins/darkroom/masks", "always_on_panel",
  N_ ("keep the mask panel open beside the canvas"), false
};
inline const setting<bool> forget_opacity{
  "plugins/darkroom/masks", "opacity_not_sticky",
  N_ ("remember last shape's opacity"), false
};
inline const setting<bool> notes{ "plugins/darkroom/masks",
                                  "show_preset_notes",
                                  N_ ("show preset help notes (beginners)"),
                                  true };
inline const setting<bool> handle_visible{ "plugins/darkroom/masks",
                                           "show_panel_handle",
                                           N_ ("show the resize handle"),
                                           true };
inline const setting<bool> focus_row{ "plugins/darkroom/masks",
                                      "show_focus_row",
                                      N_ ("show focused module under header"),
                                      true };
inline const setting<int> divider{ "plugins/darkroom/masks",
                                   "docked_split_position",
                                   N_ ("mask panel divider"),
                                   0,
                                   0,
                                   65536 };
inline const setting<int> dock_width{
  "layout/darkroom", "mask_width", N_ ("mask panel width"), 300, 174, 600
};
}
