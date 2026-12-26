/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/box_filters.h"
#include "ir/edit_binding.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
inline double
box_fraction (float value)
{
  return std::min (100.f, value + 1.f) / 100.;
}

struct box_filter
{
  int limit;

  int
  radius (float size, double scale) const
  {
    // size selects an integer radius in the original before resampling
    const int original = int (limit * box_fraction (size));
    return int (std::ceil (std::min (double (limit), original * scale)));
  }

  input_area
  needs (float size, const operation_frame &frame, output_area window) const
  {
    return around (window, BOX_ITERATIONS * radius (size, frame.scale), frame);
  }

  // two transposed planes plus the sums, which have up to twice their size
  static constexpr operation_memory memory{ 4 * sizeof (float) };
};

inline constexpr box_filter highpass_blur{ 16 }, bloom_blur{ 256 };
}
