/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "color.h"
#include <limits>
#include <vector>

namespace dt
{
// a steep last segment can raise legal scene light beyond the float range
inline Halide::Expr
finite_curve (Halide::Expr value)
{
  using namespace Halide;
  constexpr float maximum = std::numeric_limits<float>::max ();
  return select (is_finite (value), value, value < 0.f, -maximum, maximum);
}

// coefficients fitted by dt_iop_estimate_exp in develop/imageop_math.h
template <typename Coefficients>
Halide::Expr
eval_exp (const Coefficients &coeff, Halide::Expr value)
{
  return coeff[1] * Halide::pow (value * coeff[0], coeff[2]);
}

template <typename Table, typename Coefficients>
Halide::Expr
curve (const Table &table, const Coefficients &coeff, Halide::Expr value,
       Halide::Expr end = 1.f)
{
  using namespace Halide;
  const Expr index = cast<int> (clamp (value * 65536.f, 0.f, 65535.f));
  return select (value < end, table (index), eval_exp (coeff, value));
}

// sample the quantized curve at the selected bin and four highlight
// anchors without materializing a 65536-entry table
inline Halide::Expr
fitted_curve (Halide::Expr value, const auto &sample)
{
  using namespace Halide;
  const Expr white = sample (65535);
  Expr exponent = 0.f;
  for (const float x : { .7f, .8f, .9f })
    exponent += log (sample (int (x * 65536)) / white) / log (Expr (x));
  const std::array<Expr, 3> fit{ 1.f, white, exponent / 3.f };
  return curve (sample, fit, value);
}

inline Halide::Expr
adjust_lightness (Halide::Expr lightness, Halide::Expr contrast,
                  Halide::Expr brightness, float boost)
{
  using namespace Halide;
  const Expr excess = abs (contrast) - 1.f;
  const Expr strength = boost * excess * excess;
  const Expr scale
      = select (contrast < 0.f, -1.f, 1.f) * sqrt (1.f + strength);
  const Expr adjusted = fitted_curve (
      strict_float (lightness / 100.f),
      [&] (Expr index)
        {
          const Expr x = cast<float> (index) / 65536.f;
          const Expr u = 2.f * x - 1.f;
          return select (
              excess <= 0.f, contrast * (100.f * x - 50.f) + 50.f,
              50.f * (scale * u / sqrt (1.f + strength * u * u) + 1.f));
        });
  const Expr gamma
      = select (brightness >= 0.f, 1.f / (1.f + brightness), 1.f - brightness);
  return fitted_curve (
      strict_float (adjusted / 100.f), [&] (Expr index)
        { return 100.f * pow (cast<float> (index) / 65536.f, gamma); });
}

// preserve the 16-bit steps of the levels curve below white
inline Halide::Expr
levels (Halide::Expr x, Halide::Expr black, Halide::Expr range,
        Halide::Expr gamma)
{
  using namespace Halide;
  const Expr value = max ((x - black) / range, 0.f);
  const Expr sample
      = select (value < 1.f, floor (value * 65536.f) / 65536.f, value);
  return pow (sample, gamma);
}

template <typename Table>
Halide::Expr
sample_lut (const Table &lut, Halide::Expr position)
{
  using namespace Halide;
  const Expr last = lut.dim (0).extent () - 1;
  position = clamp (position, 0.f, cast<float> (last));
  const Expr index = clamp (cast<int> (position), 0, last - 1);
  return lerp (lut (index), lut (index + 1), position - index);
}

// profile and saturation curves include both endpoints
template <typename Table>
Halide::Expr
interpolate_lut (const Table &lut, Halide::Expr value)
{
  return sample_lut (lut, value * (lut.dim (0).extent () - 1));
}

// lowlight and color zones extend the last bin to one
template <typename Table>
Halide::Expr
lookup (const Table &lut, Halide::Expr value)
{
  return sample_lut (lut, value * lut.dim (0).extent ());
}

// profile curves interpolate adjacent samples. A negative first sample marks
// an identity channel
template <typename Table, typename Coefficients>
Halide::Expr
trc (const Table &lut, const Coefficients &coeff, Halide::Expr value)
{
  const Halide::Expr sample = interpolate_lut (lut, value);
  return Halide::select (lut (0) < 0.f, value, value < 1.f, sample,
                         eval_exp (coeff, value));
}

template <typename Tables, typename Coefficients>
RGB
apply_trc (const RGB &rgb, const Tables &luts, const Coefficients &coeff)
{
  RGB result;
  for (int c = 0; c < 3; c++)
    {
      const std::array<Halide::Expr, 3> fit
          = { coeff[3 * c], coeff[3 * c + 1], coeff[3 * c + 2] };
      result[c] = trc (luts[c], fit, rgb[c]);
    }
  return result;
}

// a chart calibration maps its measured interval and leaves other light alone
template <typename Table>
Halide::Func
chart_curve (const Table &curve, Halide::Expr y,
             const std::vector<Halide::Var> &position)
{
  using namespace Halide;
  RDom j (0, curve.dim (1).extent () - 1);
  Func mapped;
  mapped (position) = y;
  const Expr t = (y - curve (0, j)) / (curve (0, j + 1) - curve (0, j));
  mapped (position)
      = select (y >= curve (0, j) && y <= curve (0, j + 1),
                lerp (curve (1, j), curve (1, j + 1), t), mapped (position));
  return mapped;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
