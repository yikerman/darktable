/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/buffer.h"

#include <array>
#include <optional>

namespace dt
{
struct bayer_pattern
{
  // row-major sites of the 2x2 cell, addressed in absolute sensor coordinates
  std::array<std::uint8_t, 4> sites;
  std::uint8_t at (int x, int y) const;
  std::uint32_t filters () const;
  bool operator== (const bayer_pattern &) const = default;
};

struct grid_map
{
  pixel_rect area;
  sample_grid grid;
  bool transpose;
  int x0, y0, dx, dy;

  grid_map (pixel_rect active, int exif_orientation, sample_grid output = {});
  pixel_rect bounds () const;
  // integers are sample centers on both sides of the mapping
  pixel_point forward (pixel_point source) const;
  pixel_point reverse (pixel_point output) const;
  std::optional<pixel_rect> required (pixel_rect output,
                                      double radius = 0) const;
  bayer_pattern oriented (bayer_pattern sensor) const;

  template <coordinate_space From, coordinate_space To>
  operator transform<From, To> () const
  {
    return { tag<To> (bounds ()), [map = *this] (point_in<From> p)
               { return tag<To> (map.forward (p)); },
             [map = *this] (point_in<To> p)
               { return tag<From> (map.reverse (p)); } };
  }
};
}
