/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "tests/unit/support/render.h"

namespace dt::cases
{
// the tone equalizer maps [1/256,1] to [0,1], then takes the square root
inline constexpr float half_mask = (1.f + 255.f / 4) / 256;

inline decoded_image
tone_chart (source_id source, float alpha)
{
  constexpr pixel_rect bounds{ 0, 0, 32, 32 };
  auto pixels = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      {
        for (int c = 0; c < 3; ++c)
          pixels (x, y, c) = half_mask;
        pixels (x, y, 3) = alpha;
      }
  pixels (0, 0, 0) = 1;
  for (int c = 0; c < 3; ++c)
    pixels (31, 31, c) = 2;
  return rgb_original (source, pixels);
}
}
