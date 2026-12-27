/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdint>

namespace dt::ops
{
struct grain_settings
{
  static constexpr auto name = "grain";
  static constexpr double iso_factor = 213.2;
  static constexpr int response_size = 128;
  float scale = 1600 / iso_factor, strength = 25, midtones_bias = 100;
  std::int32_t seed = -1;
};
}
