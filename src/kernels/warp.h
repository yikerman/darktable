/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "geometry.h"
#include <array>

namespace dt
{
// match the sine approximation in common/math.h used by the Lanczos taps
inline Halide::Expr
warp_sine (Halide::Expr x)
{
  const Halide::Expr s = 0x1.9f02f4p-2f * x * (3.14159265f - Halide::abs (x));
  return s * (.225f * (Halide::abs (s) - 1.f) + 1.f);
}

inline Halide::Expr
warp_weight (Halide::Expr t, Halide::Expr width, Halide::Expr lanczos)
{
  using namespace Halide;
  constexpr float pi = 3.14159265f, eps = 1e-9f;
  const Expr a = abs (t), square = t * t;
  const Expr cubic = .5f
                     * select (a <= 1.f, a * (3.f * square - 5.f * a) + 2.f,
                               a * (5.f * a - 8.f - square) + 4.f);
  const Expr whole = cast<int> (t);
  const Expr sign = select ((whole & 1) != 0, -1.f, 1.f);
  const Expr sinc = (width * sign * warp_sine (pi * (t - whole))
                         * warp_sine (pi * t / width)
                     + eps)
                    / (pi * pi * square + eps);
  return strict_float (select (width == 1, 1.f - a, lanczos, sinc, cubic));
}

// mirror about the edge pixel, including for windows narrower than the support
inline Halide::Expr
warp_index (Halide::Expr i, Halide::Expr extent)
{
  using namespace Halide;
  const Expr edge = extent - 1;
  const Expr j = i % max (1, 2 * edge);
  return clamp (min (j, 2 * edge - j), 0, edge);
}

// positions are in the image grid. Only positions in the first pixel
// beyond a border can still sample the image
template <typename Image>
Halide::Expr
warp (const Image &input, Halide::Expr x, Halide::Expr y, Halide::Expr c,
      Halide::Expr width, Halide::Expr lanczos, Halide::Expr inside = {})
{
  using namespace Halide;
  const Expr x0 = input.dim (0).min (), y0 = input.dim (1).min ();
  const Expr w = input.dim (0).extent (), h = input.dim (1).extent ();
  // subtract the tile origin only from integer indices. subtracting it
  // before computing tap weights rounds the fraction differently per tile
  if (!inside.defined ())
    inside = x >= x0 - 1.f && x < x0 + w && y >= y0 - 1.f && y < y0 + h;
  const Expr ix = cast<int> (floor (select (inside, x, 0.f))) - width + 1;
  const Expr iy = cast<int> (floor (select (inside, y, 0.f))) - width + 1;

  // the largest supported filter has six taps along each axis
  std::array<Expr, 6> sx, wx;
  Expr norm_x = 0.f, norm_y = 0.f, value = 0.f;
  for (int i = 0; i < 6; ++i)
    {
      sx[i] = x0 + warp_index (ix - x0 + i, w);
      wx[i] = warp_weight (x - ix - i, width, lanczos);
      norm_x += select (i < 2 * width, wx[i], 0.f);
    }
  for (int j = 0; j < 6; ++j)
    {
      const Expr sy = y0 + warp_index (iy - y0 + j, h);
      const Expr wy = warp_weight (y - iy - j, width, lanczos);
      Expr row = 0.f;
      for (int i = 0; i < 6; ++i)
        row += select (i < 2 * width, wx[i] * input (sx[i], sy, c), 0.f);
      norm_y += select (j < 2 * width, wy, 0.f);
      value += select (j < 2 * width, row * wy, 0.f);
    }
  return select (inside, value / select (lanczos, norm_x * norm_y, 1.f), 0.f);
}

template <typename Image, typename Matrix>
Halide::Expr
warp_projective (const Image &input, const Matrix &inverse, Halide::Expr x,
                 Halide::Expr y, Halide::Expr c, Halide::Expr width,
                 Halide::Expr lanczos, Halide::Expr scale, Halide::Expr dx,
                 Halide::Expr dy)
{
  using namespace Halide;
  const auto row = [&] (int i)
    {
      return fma (inverse[3 * i + 1], y, inverse[3 * i] * x)
             + inverse[3 * i + 2];
    };
  const Expr z = row (2);
  const auto inside = [&] (int i, Expr offset)
    {
      // combine the rows before projection. Rounding the quotient first can
      // move an interior sample onto the excluded upper edge
      const auto distance = [&] (Expr edge)
        {
          const auto coefficient = [&] (int j)
            {
              return fma (offset - edge, inverse[6 + j],
                          inverse[3 * i + j] * scale);
            };
          return strict_float (fma (coefficient (1), y, coefficient (0) * x)
                               + coefficient (2));
        };
      const Expr lo = distance (input.dim (i).min () - 1);
      const Expr hi = distance (input.dim (i).max () + 1);
      return select (z > 0.f, lo >= 0.f && hi < 0.f,
                     z < 0.f && lo <= 0.f && hi > 0.f);
    };
  return warp (input, row (0) / z * scale + dx, row (1) / z * scale + dy, c,
               width, lanczos, inside (0, dx) && inside (1, dy));
}

template <typename Input, typename Output>
void
schedule_warp (const Halide::Target &target, Input &input, Output &output,
               Halide::Var x, Halide::Var y, Halide::Var c, Halide::Expr width,
               Halide::Expr lanczos)
{
  schedule_geometry (target, input, output, x, y, c);
  // eliminate unused taps and filter polynomials outside the pixel loop
  output.specialize (width == 1);
  output.specialize (width == 2 && !lanczos);
  output.specialize (width == 2);
  output.specialize (width == 3);
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
