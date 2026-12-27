/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <array>

namespace dt::ops
{
enum class agx_base
{
  output,
  working,
  rec2020,
  display_p3,
  adobe_rgb,
  srgb
};
struct agx_primaries
{
  agx_base base = agx_base::rec2020;
  bool disabled = false, reverse = false;
  std::array<float, 3> inset{ .29462451f, .25861925f, .14641371f },
      rotation{ .03540329f, -.02108586f, -.06305724f };
  float boost = 1, reversal = 0;
  std::array<float, 3> outset{ .290776401758f, .263155400753f,
                               .045810721815f },
      unrotation = rotation;
  void set_from_above ();
  static agx_primaries neutral ();
  static agx_primaries smooth ();
  bool operator== (const agx_primaries &) const = default;
};

struct agx_settings
{
  static constexpr auto name = "agx";
  static constexpr auto aliases
      = "tone mapping|view transform|display transform";
  float black_ev = -10, white_ev = 6.5f, scaling = .1f;
  float pivot_x = 10.f / 16.5f, pivot_y = .18f, contrast = 3;
  float shoulder_power = 3.3f, toe_power = 1.5f;
  float above = 0, white = 1, hdr_purity = .5f, below = 0, black = 0;
  bool auto_gamma = false;
  float gamma = 2.2f;
  float slope = 1, lift = 0, brightness = 1, saturation = 1,
        preserve_hue = .6f;
  agx_primaries primaries{};

  float
  range () const
  {
    return white_ev - black_ev;
  }
  float
  pivot_ev () const
  {
    return black_ev + pivot_x * range ();
  }
  void set_range (float low, float high);
  bool operator== (const agx_settings &) const = default;
};
}
