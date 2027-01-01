/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/coords.hpp"
#include <array>
#include <mdspan>
#include <optional>

namespace dt
{
struct operation_frame;

namespace ops
{
struct ca_grid
{
  static constexpr int block = 112;
  pixel_rect sensor;
  int width = (sensor.width + 16) / block + 1;
  int height = (sensor.height + 16) / block + 1;

  std::size_t
  size () const
  {
    return std::size_t (width) * height;
  }
  static std::optional<ca_grid> for_frame (const operation_frame &frame);
};

// the estimates are vertical and horizontal for red, then blue.
// each iteration includes the previous measurements in its variance
struct ca_fit
{
  using statistics
      = std::mdspan<const float, std::extents<int, std::dynamic_extent,
                                              std::dynamic_extent, 4, 3>>;
  using field = std::mdspan<
      float, std::extents<int, std::dynamic_extent, std::dynamic_extent, 4>>;

  int order = 4;
  bool legacy_fit = false;
  std::array<float, 4> sum{}, squares{}, count{};

  bool fit (const ca_grid &grid, statistics stats, field shifts);
};
}
}
