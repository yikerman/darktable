/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <optional>

namespace dt::ops
{
enum class levels_mode
{
  linked,
  independent
};

enum class preserve_colors
{
  none,
  luminance,
  maximum,
  average,
  sum,
  norm,
  power
};

using level_points = std::array<float, 3>;
inline constexpr level_points default_levels{ 0, .5f, 1 };

struct rgblevels_settings
{
  static constexpr auto name = "rgblevels";
  levels_mode mode = levels_mode::linked;
  preserve_colors preserve = preserve_colors::luminance;
  std::array<level_points, 3> levels{ default_levels, default_levels,
                                      default_levels };
};

level_points move_level (level_points levels, unsigned handle, float position);
level_points pick_level (level_points levels, unsigned handle, float sample);
std::optional<level_points> automatic_levels (float low, float high);
}
