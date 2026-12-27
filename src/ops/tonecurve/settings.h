/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/curve.h"

namespace dt::ops
{
enum class tone_space
{
  lab,
  independent,
  xyz,
  rgb
};

struct tonecurve_settings
{
  static constexpr auto name = "tonecurve";
  tone_space space = tone_space::rgb;
  std::array<interpolation, 3> methods{ interpolation::monotone_hermite,
                                        interpolation::monotone_hermite,
                                        interpolation::monotone_hermite };
  int preserve_colors = 3;
  bool unbound_ab = true;
  std::array<curve_points, 3> curves{
    curve_points{ { 0, 0 }, { 1, 1 } },
    curve_points{ { 0, 0 }, { .5, .5 }, { 1, 1 } },
    curve_points{ { 0, 0 }, { .5, .5 }, { 1, 1 } }
  };
};
}
