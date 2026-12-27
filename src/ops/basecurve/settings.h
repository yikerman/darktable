/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/curve.h"
#include "ir/edit_binding.h"

namespace dt::ops
{
struct basecurve_settings
{
  static constexpr auto name = "basecurve";
  curve_points points{ { 0, 0 },    { .005, .0025 }, { .15, .30 },
                       { .4, .70 }, { .75, .95 },    { 1, 1 } };
  interpolation method = interpolation::monotone_hermite;
  std::int32_t preserve_colors = 1, exposure_fusion = 0;
  float exposure_stops = 1, exposure_bias = 1;
};
basecurve_settings basecurve_defaults (std::string_view make,
                                       std::string_view model, bool secondary,
                                       bool per_camera,
                                       std::string_view alternate_make = {},
                                       std::string_view alternate_model = {});
int fusion_levels (const operation_frame &);
}
