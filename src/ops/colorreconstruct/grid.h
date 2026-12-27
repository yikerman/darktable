/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"
#include "ops/colorreconstruct/settings.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
struct reconstruction_grid
{
  int columns, rows, depth;
  float spatial, range;

  reconstruction_grid (const colorreconstruct_settings &p,
                       const operation_frame &frame)
  {
    const auto step
        = std::max (p.spatial, 1.f) * std::min (float (frame.scale), 1.f);
    const auto bins = [] (float count, int limit)
      { return int (std::clamp (std::round (count), 4.f, float (limit))); };
    columns = bins (frame.bounds.width / step, 500) + 1;
    rows = bins (frame.bounds.height / step, 500) + 1;
    depth = bins (100.f / std::max (p.range, .1f), 100) + 1;
    spatial = std::max (float (frame.bounds.width) / (columns - 1),
                        float (frame.bounds.height) / (rows - 1));
    range = 100.f / (depth - 1);
  }

  struct span
  {
    int first, size;
  };

  span
  nodes (int offset, int length, int count) const
  {
    const auto cell = [this, count] (int pixel)
      { return std::min (int (float (pixel) / spatial), count - 2); };
    const int first = cell (offset);
    return { first, cell (offset + length - 1) - first + 2 };
  }
};
}
