/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "cfa.h"

#include <array>
#include <cmath>

namespace dt
{
// the opponent estimate omits the final row and column. Segmentation
// instead partitions the entire opposed mosaic into 3x3 cells
template <bool cells, typename Image, typename Values>
std::array<Halide::Expr, 3>
highlight_means (const Image &input, const Sensor &sensor,
                 const Values &correction, Halide::Expr x, Halide::Expr y)
{
  using namespace Halide;
  const Func src = BoundaryConditions::repeat_edge (input);
  std::array<Expr, 3> mean{ 0.f, 0.f, 0.f };
  Expr count[3] = { 0, 0, 0 };
  for (int j = 0; j < 3; j++)
    for (int i = 0; i < 3; i++)
      {
        const Expr u = x + i, v = y + j;
        const Expr valid = u >= input.dim (0).min ()
                           && u < input.dim (0).max () + int (cells)
                           && v >= input.dim (1).min ()
                           && v < input.dim (1).max () + int (cells);
        const Expr channel = sensor.color (u, v);
        const Expr value
            = cells ? Expr (src (u, v, 0)) : max (0.f, src (u, v, 0));
        for (int c = 0; c < 3; ++c)
          {
            const Expr take = valid && channel == c;
            mean[c] += select (take, value, 0.f);
            count[c] += cast<int> (take);
          }
      }
  for (int c = 0; c < 3; ++c)
    {
      const Expr value = correction[c] * mean[c] / max (count[c], 1);
      mean[c] = cells ? select (value < 0.f, -1.f, 1.f)
                            * pow (abs (value), 1.f / 3.f)
                      : pow (value, 1.f / 3.f);
    }
  return mean;
}

inline Halide::Expr
opponent_mean (const std::array<Halide::Expr, 3> &mean, Halide::Expr c)
{
  return .5f
         * Halide::mux (
             c, { mean[1] + mean[2], mean[0] + mean[2], mean[0] + mean[1] });
}

inline Halide::Expr
highlight_blur (Halide::Func src, Halide::Expr x, Halide::Expr y,
                const float sigma)
{
  Halide::Expr sum = 0.f;
  float norm = 0.f;
  for (int j = -4; j <= 4; j++)
    for (int i = -4; i <= 4; i++)
      if (const int r2 = i * i + j * j; r2 <= 20)
        {
          const float weight = std::exp (-.5f * r2 / (sigma * sigma));
          sum += weight * src (x + i, y + j);
          norm += weight;
        }
  return sum / norm;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
