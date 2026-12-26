/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cmath>
#include <cstdint>

namespace dt::ops
{
struct blurs_settings
{
  static constexpr auto name = "blurs";
  std::int32_t radius = 1; // samples at full resolution

  int
  reach (double scale) const
  {
    return int (std::lround (radius * scale));
  }
  bool operator== (const blurs_settings &) const = default;
};
}

namespace dt
{
using ops::blurs_settings;
}
