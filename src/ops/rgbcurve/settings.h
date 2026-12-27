/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/curve.h"
#include <cstdint>

namespace dt::ops
{
struct rgb_curve
{
  curve_points points{ { 0, 0 }, { 1, 1 } };
  interpolation method = interpolation::monotone_hermite;
  bool operator== (const rgb_curve &) const = default;
};

enum class rgbcurve_mode
{
  linked,
  independent
};

struct rgbcurve_settings
{
  static constexpr auto name = "rgbcurve";
  std::array<rgb_curve, 3> channels{};
  rgbcurve_mode mode = rgbcurve_mode::linked;
  bool compensate_middle_grey = false;
  std::int32_t preserve_colors = 1;

  bool supports_chart () const;
  void set_mode (rgbcurve_mode next);
  void compensate (bool enable);
};

rgb_curve picked_curve (double low, double mean, double high,
                        double increment);
rgbcurve_settings chart_rgbcurve (std::span<const float> tone);
}
