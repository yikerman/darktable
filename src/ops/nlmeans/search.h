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
struct nlmeans_search
{
  float scale;
  int patch, logical_radius, reach;

  nlmeans_search (float radius, double frame_scale)
      : scale (float (std::min (frame_scale, 2.))),
        patch (int (std::ceil (radius * scale))),
        logical_radius (int (std::ceil (7 * scale))),
        reach (int (logical_radius * scale))
  {
  }
};
}
