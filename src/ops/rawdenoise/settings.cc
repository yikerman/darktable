/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rawdenoise/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"

#include <cmath>

namespace dt::ops
{
using s = rawdenoise_settings;

float
rawdenoise_curve (const s::curve &values, double x)
{
  const int i = std::min (int (4 * x), 3);
  const double u = 4 * x - i;
  const float a = values[std::max (0, i - 1)], b = values[i],
              c = values[i + 1], d = values[std::min (4, i + 2)];
  const double cubic = 3 * (b - c) + d - a;
  const double quadratic = 2 * a - 5 * b + 4 * c - d;
  const double value = b + .5 * u * ((c - a) + u * (quadratic + u * cubic));
  return float (std::clamp (value, 0., 1.));
}

s::curve
rawdenoise_adjust (s::curve values, double x, double y, double radius)
{
  for (int i = 0; i < 5; ++i)
    {
      const double t = (x - i * .25) / radius;
      values[i] = float (std::lerp (double (values[i]), y, std::exp (-t * t)));
    }
  return values;
}

static input_area
_needs (const s &p, const operation_frame &frame, output_area window)
{
  if (p.threshold == 0)
    return next (window);
  // five dyadic steps span 31 plane samples. X-Trans also needs two sites
  // for the asymmetric side columns and extension of the completed rows
  return around (window, frame.facts->xtrans ? 33 : 62, frame);
}

static operation_memory
_memory (const s &p, const operation_frame &)
{
  return { .managed_bytes_per_pixel
           = p.threshold == 0 ? 0 : 4 * sizeof (float) };
}

static bool
_valid (const s &p)
{
  // dragging keeps the initial distance from the curve, at most one unit
  for (const auto &curve : p.bands)
    for (float y : curve)
      if (y < -1 || y > 2)
        return false;
  return true;
}

extern const operation_spec rawdenoise_spec = operation_definition<s>{
  .label = N_ ("raw denoise"),
  .model = color_model::none,
  .fields = { { .key = "threshold",
                .value = &s::threshold,
                .label = N_ ("noise threshold"),
                .digits = 3,
                .soft_max = .1 },
              { .key = "all",
                .value = [] (auto &p) -> auto & { return p.bands[0]; },
                .label = N_ ("all"),
                .hidden = true },
              { .key = "red",
                .value = [] (auto &p) -> auto & { return p.bands[1]; },
                .label = N_ ("R"),
                .hidden = true },
              { .key = "green",
                .value = [] (auto &p) -> auto & { return p.bands[2]; },
                .label = N_ ("G"),
                .hidden = true },
              { .key = "blue",
                .value = [] (auto &p) -> auto & { return p.bands[3]; },
                .label = N_ ("B"),
                .hidden = true } },
  .needs = _needs,
  .memory = _memory,
  .valid = _valid,
  .order = 7
};
}
