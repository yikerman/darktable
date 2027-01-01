/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/masks/brush.h"
#include "ui/gui/settings.hpp"
#include <glib/gi18n.h>

namespace dt::masks
{
inline const setting<int> pressure_sensitivity{
  "masks",
  "pressure_sensitivity",
  N_ ("pressure"),
  int (pressure_mode::off),
  0,
  5,
  { { int (pressure_mode::off), N_ ("off"), "off" },
    { int (pressure_mode::hardness_relative), N_ ("hardness (relative)"),
      "hardness (relative)" },
    { int (pressure_mode::hardness_absolute), N_ ("hardness (absolute)"),
      "hardness (absolute)" },
    { int (pressure_mode::opacity_relative), N_ ("opacity (relative)"),
      "opacity (relative)" },
    { int (pressure_mode::opacity_absolute), N_ ("opacity (absolute)"),
      "opacity (absolute)" },
    { int (pressure_mode::size_relative), N_ ("brush size (relative)"),
      "brush size (relative)" } }
};
inline const setting<int> smoothing{
  "masks",
  "brush_smoothing",
  N_ ("smoothing"),
  int (brush_smoothing::medium),
  0,
  2,
  { { int (brush_smoothing::low), N_ ("low"), "low" },
    { int (brush_smoothing::medium), N_ ("medium"), "medium" },
    { int (brush_smoothing::high), N_ ("high"), "high" } }
};

inline void
read_brush_settings (brush &tip, const settings_store &preferences)
{
  tip.pressure = pressure_mode (preferences.get (pressure_sensitivity));
  tip.smoothing = brush_smoothing (preferences.get (smoothing));
}

inline bool
continuous_drawing (GtkWidget *widget)
{
  auto *seat = gdk_display_get_default_seat (gtk_widget_get_display (widget));
  auto *keyboard = seat ? gdk_seat_get_keyboard (seat) : nullptr;
  return keyboard
         && (gdk_device_get_modifier_state (keyboard) & GDK_CONTROL_MASK);
}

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
inline const setting<int> channel_display{
  "darkroom/ui",
  "channel_display",
  N_ ("display of individual color channels"),
  1,
  0,
  1,
  { { 1, N_ ("false color"), "false color" },
    { 0, N_ ("grayscale"), "grayscale" } }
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
