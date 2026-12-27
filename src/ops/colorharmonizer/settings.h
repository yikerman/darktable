/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>
#include <cstdint>

namespace dt::ops
{
enum class harmony_rule
{
  monochromatic,
  analogous,
  analogous_complementary,
  complementary,
  split_complementary,
  dyad,
  triad,
  tetrad,
  square,
  custom
};

struct colorharmonizer_settings
{
  static constexpr auto name = "colorharmonizer";
  harmony_rule rule = harmony_rule::complementary;
  float anchor_hue = .1f, pull_strength = 0, neutral_protection = .5f,
        pull_width = 1;
  std::array<float, 4> custom_hue{ 0, .25f, .5f, .75f };
  std::int32_t num_custom_nodes = 4;
  std::array<float, 4> node_saturation{ 1, 1, 1, 1 };
  float smoothing = 0;
};
}
