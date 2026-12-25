/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
// a gain for each color of the sensor
struct temperature_settings
{
  static constexpr auto name = "temperature";
  float red = 1, green = 1, blue = 1, various = 1;
  bool operator== (const temperature_settings &) const = default;
};
}

namespace dt
{
using ops::temperature_settings;
}
