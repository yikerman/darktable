/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt
{
struct render_options;
}

namespace dt::ops
{
enum class dither_method
{
  random,
  fs1_gray,
  fs1_rgb,
  fs2_gray,
  fs2_rgb,
  fs4_gray,
  fs4_rgb,
  fs6_gray,
  fs8_rgb,
  fs16_rgb,
  automatic,
  posterize2,
  posterize3,
  posterize4,
  posterize5,
  posterize6,
  posterize7,
  posterize8
};

constexpr bool
explicit_diffusion (dither_method method)
{
  return method >= dither_method::fs1_gray
         && method <= dither_method::fs16_rgb;
}

bool automatic_diffusion (const render_options &options);

struct dither_settings
{
  static constexpr auto name = "dither";
  static constexpr auto aliases = "dithering|posterization|reduce bit depth";
  dither_method method = dither_method::automatic;
  float damping = -100;
};
}
