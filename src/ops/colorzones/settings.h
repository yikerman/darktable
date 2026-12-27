/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/curve.h"

namespace dt::ops
{
enum class zone_axis
{
  lightness,
  chroma,
  hue
};

enum class zone_mode
{
  smooth,
  strong
};

struct colorzones_settings
{
  static constexpr auto name = "colorzones";
  zone_axis channel = zone_axis::hue;
  zone_mode mode = zone_mode::smooth;
  float strength = 0;
  std::array<interpolation, 3> methods{ interpolation::catmull_rom,
                                        interpolation::catmull_rom,
                                        interpolation::catmull_rom };
  std::array<curve_points, 3> curves{ neutral (), neutral (), neutral () };

  curve_points
  neutral () const
  {
    return channel == zone_axis::hue ? curve_points{ { .25, .5 }, { .75, .5 } }
                                     : curve_points{ { 0, .5 }, { 1, .5 } };
  }
  curve_sampling
  sampling (int axis) const
  {
    const auto &p = curves[axis];
    // explicit coincident endpoints already provide both sides of the seam
    const bool periodic
        = channel == zone_axis::hue && (p.front ().x > 0 || p.back ().x < 1);
    return periodic ? curve_sampling::periodic : curve_sampling::bounded;
  }
  void
  sample (int axis, std::span<float> values, double gain = 1) const
  {
    sample_curve (curves[axis], methods[axis], values, sampling (axis), gain);
  }
  bool operator== (const colorzones_settings &) const = default;
};

struct colorzones_view
{
  zone_axis axis = zone_axis::lightness;
};
}
