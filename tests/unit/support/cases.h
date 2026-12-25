/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace dt::cases
{
using rgba = std::array<float, 4>;
struct region
{
  int x, y, width, height;
  bool operator== (const region &) const = default;
};

inline constexpr region chart_region{ 7, 13, 5, 3 };
inline constexpr std::array<rgba, 15> chart{ { { 0.3125, -0.25, 2, 0.75 },
                                               { 0.125, 1, -0.5, 0.375 },
                                               { 0, 0, 0, 0 },
                                               { 0.5, 0.5, 0.5, 0.875 },
                                               { 1, 1, 1, 1 },
                                               { 1, 0, 0, 0.25 },
                                               { 0, 1, 0, 0.5 },
                                               { 0, 0, 1, 1 },
                                               { -0.125, 2, 0.125, 0.625 },
                                               { 0.375, 0.25, 0.5, 0.125 },
                                               { 0.0625, 0, 0, 1 },
                                               { 0, 0.125, 0, 1 },
                                               { 0, 0, 0.25, 1 },
                                               { 4, 2, 0.5, 0.75 },
                                               { 0.25, 0.125, 0, 0.5 } } };
static_assert (chart.size () == chart_region.width * chart_region.height);

struct sensor_facts
{
  region full, active;
  std::string_view cfa;
  int black, white, exif_orientation;
  bool operator== (const sensor_facts &) const = default;
};
inline constexpr sensor_facts sensor{ { 0, 0, 6, 4 }, { 1, 1, 5, 3 },
                                      "RGGB",         64,
                                      1023,           6 };
inline constexpr std::array<std::uint16_t, 24> bayer{
  64, 100, 65, 101, 66,   102, 200, 300, 201, 301, 202, 302,
  67, 103, 68, 104, 1023, 105, 203, 303, 204, 304, 205, 305
};
static_assert (bayer.size () == sensor.full.width * sensor.full.height);

// +1 EV, normal blend at half coverage where candidate red >= 0.5,
// then -1 EV reusing that coverage. both black offsets are zero
struct masked_sample
{
  int index;
  float coverage;
  rgba first, second;
};
inline constexpr masked_sample crossing{
  0, 0.5, { 0.46875, -0.375, 3, 0.75 }, { 0.3515625, -0.28125, 2.25, 0.75 }
};
inline constexpr masked_sample below{
  1, 0, { 0.125, 1, -0.5, 0.375 }, { 0.125, 1, -0.5, 0.375 }
};

inline bool
matches (const rgba &actual, const rgba &expected)
{
  for (int c = 0; c < 3; ++c)
    if (!(std::abs (actual[c] - expected[c])
          <= 1e-6f * (1 + std::abs (expected[c]))))
      return false;
  return actual[3] == expected[3];
}
}
