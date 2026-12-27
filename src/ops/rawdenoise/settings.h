/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>

namespace dt::ops
{
struct rawdenoise_settings
{
  static constexpr auto name = "rawdenoise";
  using curve = std::array<float, 5>;
  static constexpr curve neutral{ .5f, .5f, .5f, .5f, .5f };

  float threshold = .01f;
  std::array<curve, 4> bands{ neutral, neutral, neutral, neutral };
  bool operator== (const rawdenoise_settings &) const = default;
};

float rawdenoise_curve (const rawdenoise_settings::curve &values, double x);
rawdenoise_settings::curve
rawdenoise_adjust (rawdenoise_settings::curve values, double x, double y,
                   double radius);
}
