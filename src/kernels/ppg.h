/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
struct Ppg
{
  Halide::Func green;
  Halide::Expr pixel;

  Ppg (Halide::Var x, Halide::Var y, Halide::Var c, Halide::Func raw,
       Halide::Func color, Halide::Func edge, Halide::Func filtered = {})
  {
    using namespace Halide;
    struct Estimate
    {
      Expr value, gradient;
    };
    const Expr is_green = (color (x, y) & 1) != 0;
    const Expr red_row = color (x + 1, y) == 0;
    const auto border = [&] (int channel)
      {
        Expr sum = 0.f, count = 0.f;
        for (int j = -1; j <= 1; j++)
          for (int i = -1; i <= 1; i++)
            {
              const Expr present = edge (x + i, y + j) >= 0
                                   && color (x + i, y + j) == channel;
              sum += select (present, raw (x + i, y + j), 0.f);
              count += select (present, 1.f, 0.f);
            }
        return select (color (x, y) == channel || count == 0.f, raw (x, y),
                       strict_float (sum / max (1.f, count)));
      };
    // only the interior green estimate uses the filtered mosaic
    const Func samples = filtered.defined () ? filtered : raw;
    const auto guess = [&] (int dx, int dy)
      {
        const auto sample
            = [&] (int i) { return samples (x + i * dx, y + i * dy); };
        const Expr a = sample (-1), b = sample (1), p = sample (0);
        const Expr value
            = .25f * (2.f * (a + p + b) - sample (2) - sample (-2));
        const Expr grad
            = 3.f
                  * (abs (sample (-2) - p) + abs (sample (2) - p)
                     + abs (a - b))
              + 2.f * (abs (sample (3) - b) + abs (sample (-3) - a));
        return Estimate{ clamp (strict_float (value), min (a, b), max (a, b)),
                         strict_float (grad) };
      };
    const Estimate gx = guess (1, 0), gy = guess (0, 1);
    // gradient differences below the arithmetic resolution of the local
    // signal are ties, even when a device contracts an intermediate
    const Expr epsilon = 0x1p-20f * max (1.f, abs (samples (x, y)));
    green (x, y) = max (
        0.f, select (edge (x, y) < 3, border (1), is_green, samples (x, y),
                     gx.gradient - gy.gradient > epsilon, gy.value, gx.value));
    const auto interpolate = [&] (int dx, int dy)
      {
        const Expr a = max (0.f, raw (x - dx, y - dy)),
                   b = max (0.f, raw (x + dx, y + dy));
        const Expr u = green (x - dx, y - dy), v = green (x + dx, y + dy);
        const Expr g = green (x, y);
        return Estimate{ .5f * (a + b + 2.f * g - u - v),
                         strict_float (abs (a - b) + abs (u - g)
                                       + abs (v - g)) };
      };
    const Estimate p = interpolate (1, 1), q = interpolate (-1, 1);
    const Expr difference = p.gradient - q.gradient;
    const Expr cross
        = select (difference > epsilon, q.value, difference < -epsilon,
                  p.value, .5f * (p.value + q.value));
    const auto ppg_color = [&] (int channel)
      {
        const Expr same_row = channel == 0 ? red_row : !red_row;
        const Expr at_green = select (same_row, interpolate (1, 0).value,
                                      interpolate (0, 1).value);
        return select (edge (x, y) == 0, border (channel), is_green, at_green,
                       color (x, y) == channel, raw (x, y), cross);
      };
    pixel = max (0.f,
                 mux (c, { ppg_color (0), green (x, y), ppg_color (2), 0.f }));
  }
};
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
