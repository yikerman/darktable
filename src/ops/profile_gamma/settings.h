/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt
{
struct picker_values;
}

namespace dt::ops
{
enum class transfer_mode
{
  logarithmic,
  gamma
};

struct profile_gamma_settings
{
  static constexpr auto name = "profile_gamma";
  transfer_mode mode = transfer_mode::logarithmic;
  float linear = .1f, gamma = .45f;
  float grey_point = 18, shadows_range = -5, dynamic_range = 10,
        security_factor = 0;
  // the interval before safety adjustment. a zero range marks no adjustment
  float original_black = 0, original_range = 0, original_safety = 0;
  bool operator== (const profile_gamma_settings &) const = default;
};

enum class profile_pick
{
  gray,
  black,
  range,
  levels
};

void pick_levels (profile_gamma_settings &p, profile_pick target,
                  const picker_values &v);
}
