/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
struct exposure_settings
{
  static constexpr auto name = "exposure";
  float ev = 0, black = 0;
  bool deflicker = false;
  float percentile = 50, target = -4;
  bool compensate_bias = false, compensate_highlights = true;
  bool operator== (const exposure_settings &) const = default;
};
}

namespace dt
{
using ops::exposure_settings;
}
