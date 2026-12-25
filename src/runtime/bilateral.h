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
  input_area frame;
  float sigma, spatial, range;
  int depth;

  bilateral_grid (const operation_frame &input, float radius,
                  float range_sigma)
      : frame (input.bounds)
  {
    // fit the requested spatial and Lab range bins once, before tiling
    const float step = std::max (.5f, float (radius * input.scale));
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

  // one tent for splat, two cells for convolution and one tent for slice
  int
  reach () const
  {
    return int (std::min (std::ceil (4. * sigma),
                          double (std::max (frame.width, frame.height))));
  }

  operation_memory
  memory () const
  {
    // each pass holds two grids. allow two tent endpoints and one
    // partial cell per dimension when the tile starts between grid nodes
    const auto pair = 2 * sizeof (float) * depth;
    const double edge = spatial * (double (frame.width) + frame.height);
    return { std::size_t (std::ceil (pair * double (spatial) * spatial)),
             std::size_t (std::ceil (pair * (3 * edge + 9))) };
  }
};
}
