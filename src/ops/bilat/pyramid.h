/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/contract.hpp"
#include "runtime/bilateral.h"

#include <algorithm>
#include <bit>

namespace dt::ops
{
inline constexpr int pyramid_channels = 7;

inline bilateral_grid
local_contrast_grid (const operation_frame &frame, float sigma_s,
                     float sigma_r)
{
  return { frame, float (sigma_s / std::max (1., frame.scale)), sigma_r };
}

struct laplacian_pyramid
{
  pixel_rect image;

  int
  levels () const
  {
    return std::max (0, int (std::bit_width (
                            unsigned (std::min (image.width, image.height))))
                            - 2);
  }

  int
  padding (int level) const
  {
    const int remaining = levels () - level;
    pre (remaining >= 0 && remaining < 31);
    return 1 << remaining;
  }

  pixel_rect
  inner (int level) const
  {
    return { 0, 0, ((image.width - 1) >> level) + 1,
             ((image.height - 1) >> level) + 1 };
  }

  // a level's 1:4:6:4:1 reduction has support strictly less than
  // two of its own cells, giving a constant tail in the replicated border
  pixel_rect
  gaussian (int level) const
  {
    const auto r = inner (level);
    const int border = std::min (2, padding (level) - 1);
    return { -border, -border, int (r.width + 2 * border),
             int (r.height + 2 * border) };
  }

  pixel_rect
  expandable (int level) const
  {
    const auto r = inner (level);
    const int pad = padding (level);
    // the reference repeats one expanded boundary sample, or two when
    // the last fine sample lies between two coarse samples
    return { 1 - pad, 1 - pad, int (((r.width - 1) & ~1) + 2 * pad - 1),
             int (((r.height - 1) & ~1) + 2 * pad - 1) };
  }

  pixel_rect
  reconstruction (int level) const
  {
    const auto r = inner (level);
    return { -1, -1, int (r.width + 3), int (r.height + 3) };
  }
};
}
