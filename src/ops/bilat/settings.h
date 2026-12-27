/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

namespace dt::ops
{
enum class bilat_mode
{
  grid,
  laplacian
};

struct bilat_settings
{
  static constexpr auto name = "bilat";
  static constexpr auto aliases = "clarity";
  bilat_mode mode = bilat_mode::laplacian;
  float detail = 1.25f;
  float sigma_s = .5f, sigma_r = .5f, midtone = .5f;

  bool operator== (const bilat_settings &) const = default;
};

inline constexpr float grid_coarseness = 50, grid_contrast = 20;
}
