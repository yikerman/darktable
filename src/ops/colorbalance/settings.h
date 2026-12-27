/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>

namespace dt::ops
{
enum class colorbalance_mode
{
  lift_gamma_gain,
  slope_offset_power,
  srgb
};

struct colorbalance_settings
{
  static constexpr auto name = "colorbalance";
  static constexpr auto aliases
      = "lift gamma gain|cdl|color grading|contrast|saturation|hue";

  using grade = std::array<float, 4>;
  colorbalance_mode mode = colorbalance_mode::slope_offset_power;
  grade lift{ 1, 1, 1, 1 }, gamma{ 1, 1, 1, 1 }, gain{ 1, 1, 1, 1 };
  float saturation = 1, saturation_out = 1, grey = 18, contrast = 1;
};
}
