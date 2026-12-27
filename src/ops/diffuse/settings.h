/*
    This file is part of darktable,
    Copyright (C) 2021-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <cstdint>

namespace dt::ops
{
struct diffuse_settings
{
  static constexpr auto name = "diffuse";
  static constexpr auto aliases
      = "diffusion|deconvolution|blur|sharpening|bloom|clarity|dehaze|denoise|"
        "inpaint|watercolor";
  std::int32_t iterations = 1, radius_center = 0, radius = 8;
  float first = 0, second = 0, third = 0, fourth = 0;
  float anisotropy_first = 0, anisotropy_second = 0, anisotropy_third = 0,
        anisotropy_fourth = 0;
  float sharpness = 0, regularization = 0, variance_threshold = 0,
        threshold = 0;
};

int diffuse_scales (const diffuse_settings &p, double scale);
float diffuse_scale_radius (int band);
}
