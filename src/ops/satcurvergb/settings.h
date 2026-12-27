/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/curve.h"
#include "runtime/gamut.h"
#include <algorithm>

namespace dt::ops
{
struct satcurvergb_settings
{
  static constexpr auto name = "satcurvergb";
  static constexpr auto aliases
      = "sat vs sat|saturation versus saturation|brilliance curve|satcurve";
  curve_points saturation{ { 0, .5 }, { 1, .5 } },
      brilliance{ { 0, .5 }, { 1, .5 } };
  saturation_formula formula = saturation_formula::ucs;
  bool use_guided_filter = false;
  float gf_radius = 10, gf_feathering = 1, gf_protect_center = 0,
        gf_protect_width = 0, noise_protection = 0;

  int
  radius () const
  {
    return use_guided_filter && formula == saturation_formula::ucs
               ? std::max (1, int (gf_radius))
               : 0;
  }
  bool operator== (const satcurvergb_settings &) const = default;
};

struct satcurvergb_view
{
  bool
  monitor_codes () const
  {
    return true;
  }
};
}
