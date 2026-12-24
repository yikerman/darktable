/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <algorithm>
#include <cmath>

namespace dt::ops
{
inline double bloom_fraction(float value)
{
  return std::min(100.f, value + 1.f) / 100.;
}

inline int bloom_radius(float size, double scale)
{
  // size selects an integer radius in the original before resampling
  const int radius = int(256 * bloom_fraction(size));
  return int(std::ceil(std::min(256., radius * scale)));
}
}
