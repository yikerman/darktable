/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/rgblevels.h"
#include "kernels/rgblevels_norm.h"
#include "runtime/analysis.h"
#include "runtime/operation.h"
#include "runtime/point.h"
#include "settings.h"

#include <cmath>

namespace dt::ops
{
namespace
{
float
exponent (const level_points &points)
{
  const auto [low, mid, high] = points;
  return std::pow (10.f, 2.f * ((mid - low) / (high - low)) - 1.f);
}
}

typed_settings
rgblevels_report (device_chain &chain, const image_buffer &input,
                  const rgblevels_settings &, const operation_context &)
{
  return typed_settings (input_histogram (chain, input));
}

image_buffer
rgblevels (device_chain &chain, const image_buffer &input,
           const rgblevels_settings &p, const operation_context &context)
{
  if (context.reading)
    *context.reading = rgblevels_report (chain, input, p, context);
  auto output
      = chain.allocate (context.window, input.format (), input.grid ());
  const bool linked = p.mode == levels_mode::linked;
  if (linked && p.preserve != preserve_colors::none)
    {
      const auto &matrix = working_profile (context.working).to_xyz;
      const auto &levels = p.levels[0];
      chain.submit (kernels::rgblevels_norm, input, levels[0],
                    levels[2] - levels[0], exponent (levels), int (p.preserve),
                    matrix[1], matrix[4], matrix[7], output);
    }
  else
    {
      const auto &r = p.levels[0], &g = p.levels[linked ? 0 : 1],
                 &b = p.levels[linked ? 0 : 2];
      chain.submit (kernels::rgblevels, input, r[0], g[0], b[0], r[2] - r[0],
                    g[2] - g[0], b[2] - b[0], exponent (r), exponent (g),
                    exponent (b), output);
    }
  return output;
}
}
