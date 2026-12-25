/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

#include <algorithm>
#include <cmath>

namespace dt
{
struct bilateral_grid
{
  operation_grid frame;
  float sigma, spatial, range;
  int depth;

  bilateral_grid (operation_grid frame, float radius, float range_sigma)
      : frame (frame)
  {
    // fit the requested spatial and Lab range bins once, before tiling
    const float step = std::max (.5f, float (radius * frame.scale));
    const auto spacing = [step] (int n)
      { return n / std::clamp (std::round (n / step), 4.f, 3000.f); };
    sigma = std::max (spacing (frame.width), spacing (frame.height));
    spatial = 1.f / sigma;
    const float bins
        = range_sigma > 0
              ? std::clamp (std::round (100.f / range_sigma), 4.f, 50.f)
              : 50.f;
    range = 1.f / (100.f / bins);
    depth = int (std::ceil (100.f * range)) + 1;
  }

  int
  extent (int offset, int length) const
  {
    return int ((offset + length - 1) * spatial) - int (offset * spatial) + 2;
  }

  float
  gain (float detail) const
  {
    return -detail * .04f / range;
  }

  operation_support
  support () const
  {
    // one tent for splat, two cells for convolution and one tent for slice
    const double reach = std::ceil (4. * sigma);
    const int radius = int (
        std::min (reach, double (std::max (frame.width, frame.height))));
    // each pass holds two grids. allow two tent endpoints and one
    // partial cell per dimension when the tile starts between grid nodes
    const auto pair = 2 * sizeof (float) * depth;
    const double edge = spatial * (double (frame.width) + frame.height);
    return { radius,
             std::size_t (std::ceil (pair * double (spatial) * spatial)),
             std::size_t (std::ceil (pair * (3 * edge + 9))) };
  }
};
}
