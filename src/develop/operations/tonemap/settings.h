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
inline float tone_sigma(float extent, int width, int height)
{
  return std::max(3.f, float(extent / 100. * std::min(width, height)));
}

inline std::size_t tone_vertices(float sigma, int width, int height)
{
  // projected lattice sites have x pitch sqrt(3)/2, y pitch 1 at fixed x
  // and z pitch 3*sqrt(2)/4 at fixed x,y. 512 layers cover the complete
  // finite float log luminance range times 2.5, including both end simplices
  const auto columns = std::size_t(std::ceil(width / (std::sqrt(.75) * sigma))) + 4;
  const auto rows = std::size_t(std::ceil(height / double(sigma))) + 4;
  return columns * rows * 512;
}
}
