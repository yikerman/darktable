/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/lattice.h"

namespace dt::ops
{
struct bilateral_settings
{
  static constexpr auto name = "bilateral";
  static constexpr auto aliases = "denoise (bilateral filter)";
  float radius = 15, red = .005f, green = .005f, blue = .005f;
};

struct bilateral_filter
{
  float sigma;
  int radius = 0;

  // the path must be chosen once for the full frame. a narrow edge tile
  // can otherwise switch from lattice to direct filtering or even bypass
  bilateral_filter (float spatial, const operation_frame &frame)
      : sigma (spatial * frame.scale)
  {
    const int side = std::min (frame.bounds.width, frame.bounds.height);
    const float stamp = std::floor (3.f * sigma + 1.f);
    if (sigma >= .1f && 2. * stamp < side)
      {
        const int reach = int (stamp);
        radius = std::min (side - 2 * reach, reach);
      }
  }

  bool
  direct () const
  {
    return radius <= 6;
  }
};
}
