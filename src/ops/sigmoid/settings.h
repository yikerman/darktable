/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"

namespace dt::ops
{
enum class sigmoid_method
{
  per_channel,
  rgb_ratio
};
enum class sigmoid_primaries
{
  working,
  rec2020,
  display_p3,
  adobe_rgb,
  srgb
};
struct sigmoid_settings
{
  static constexpr auto name = "sigmoid";
  static constexpr auto aliases
      = "tone mapping|view transform|display transform";
  float contrast = 1.5f, skew = 0, white = 1, black = .000152f;
  sigmoid_method method = sigmoid_method::per_channel;
  float hue = 1;
  sigmoid_primaries base = sigmoid_primaries::working;
  float red_inset = 0, red_rotation = 0;
  float green_inset = 0, green_rotation = 0;
  float blue_inset = 0, blue_rotation = 0;
  float purity = 0;

  bool operator== (const sigmoid_settings &) const = default;
};
}

namespace dt
{
using ops::sigmoid_settings;

struct sigmoid_curve
{
  float white, relation, fog, film_power, paper_power, black;
};
sigmoid_curve prepare_sigmoid (const bound_target &target,
                               const sigmoid_settings &settings = {});
}
