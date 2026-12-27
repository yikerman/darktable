/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
enum class vignette_dither
{
  off,
  eight_bit,
  sixteen_bit
};

struct vignette_settings
{
  static constexpr auto name = "vignette";
  float scale = 80, falloff_scale = 50, brightness = -.5f, saturation = -.5f;
  float center_x = 0, center_y = 0, shape = 1;
  bool autoratio = false;
  float whratio = 1;
  vignette_dither dithering = vignette_dither::off;
  bool unbound = true;
};
}
