/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <algorithm>

namespace dt::ops
{
struct censorize_settings
{
  static constexpr auto name = "censorize";
  float radius_1 = 0, pixelate = 0, radius_2 = 0, noise = 0;

  int
  block_radius (double scale, int extent) const
  {
    return int (std::min (pixelate * scale, double (extent)));
  }
};
}
