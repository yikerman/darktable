/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace dt::ops
{
enum class blur_type
{
  lens,
  motion,
  gaussian
};

struct blurs_settings
{
  static constexpr auto name = "blurs";
  static constexpr auto aliases = "blur|lens|motion";
  std::int32_t radius = 8;
  blur_type type = blur_type::lens;
  std::int32_t blades = 5;
  float concavity = 1, linearity = 1, rotation = 0;
  float angle = 0, curvature = 0, offset = 0;
  std::int32_t legacy_radius = 0; // version 1 sampled a grid of nine points

  int
  reach (double scale) const
  {
    if (legacy_radius)
      return int (std::lround (legacy_radius * scale));
    return std::max (2, int (std::lround (radius * std::min (1., scale))));
  }
  bool operator== (const blurs_settings &) const = default;
};

std::vector<float> blur_shape (const blurs_settings &, int width,
                               bool preview);
}

namespace dt
{
using ops::blurs_settings;
}
