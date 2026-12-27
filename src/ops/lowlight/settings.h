/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>

namespace dt::ops
{
using lowlight_knots = std::array<float, 6>;

struct lowlight_settings
{
  static constexpr auto name = "lowlight";
  static constexpr auto aliases = "night vision|simulate human night vision";
  float blueness = 0;
  lowlight_knots transition_x{ 0, .2f, .4f, .6f, .8f, 1 };
  lowlight_knots transition_y{ .5f, .5f, .5f, .5f, .5f, .5f };
};

inline constexpr int lowlight_samples = 65536;

class lowlight_curve
{
public:
  explicit lowlight_curve (const lowlight_settings &p);
  float operator() (float x) const;
  float sample (int i, int count) const;

private:
  lowlight_knots x, y;
  std::array<double, 6> slope;
};
}
