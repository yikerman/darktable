/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/custom_primaries.h"
#include "ops/primaries/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
namespace
{
cmsMAT3
adjustment (const primary_triangle &triangle, const primaries_settings &p)
{
  const std::array primaries{
    triangle.rotated (0, p.red_hue, 1. + p.red_purity),
    triangle.rotated (1, p.green_hue, 1. + p.green_purity),
    triangle.rotated (2, p.blue_hue, 1. + p.blue_purity)
  };
  const auto tint
      = triangle.rotated (0, p.achromatic_tint_hue, p.achromatic_tint_purity);
  return primary_matrix (primaries, tint);
}
}

image_buffer
primaries (device_chain &chain, const image_buffer &input,
           const primaries_settings &p, const operation_context &context)
{
  const auto &profile = working_profile (context.working);
  return apply_matrix (
      chain, input,
      columns (product (matrix_of (profile.from_xyz),
                        adjustment (primary_triangle (profile), p))));
}
}
