/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "color.h"

namespace dt
{
// coefficients fitted by dt_iop_estimate_exp in develop/imageop_math.h
template<typename Coefficients>
Halide::Expr eval_exp(const Coefficients &coeff, Halide::Expr value)
{
  return coeff[1] * Halide::pow(value * coeff[0], coeff[2]);
}

template<typename Table, typename Coefficients>
Halide::Expr curve(const Table &table, const Coefficients &coeff, Halide::Expr value,
                   Halide::Expr end = 1.f)
{
  using namespace Halide;
  const Expr index = cast<int>(clamp(value * 65536.f, 0.f, 65535.f));
  return select(value < end, table(index), eval_exp(coeff, value));
}

// preserve the 16-bit steps of the levels curve below white
inline Halide::Expr levels(Halide::Expr x, Halide::Expr black, Halide::Expr range, Halide::Expr gamma)
{
  using namespace Halide;
  const Expr value = max((x - black) / range, 0.f);
  const Expr sample = select(value < 1.f, floor(value * 65536.f) / 65536.f, value);
  return pow(sample, gamma);
}

template<typename Table>
Halide::Expr sample_lut(const Table &lut, Halide::Expr position)
{
  using namespace Halide;
  const Expr last = lut.dim(0).extent() - 1;
  position = clamp(position, 0.f, cast<float>(last));
  const Expr index = clamp(cast<int>(position), 0, last - 1);
  return lerp(lut(index), lut(index + 1), position - index);
}

// profile and saturation curves include both endpoints
template<typename Table>
Halide::Expr interpolate_lut(const Table &lut, Halide::Expr value)
{
  return sample_lut(lut, value * (lut.dim(0).extent() - 1));
}

// lowlight and color zones extend the last bin to one
template<typename Table>
Halide::Expr lookup(const Table &lut, Halide::Expr value)
{
  return sample_lut(lut, value * lut.dim(0).extent());
}

// profile curves interpolate adjacent samples. A negative first sample marks an identity channel
template<typename Table, typename Coefficients>
Halide::Expr trc(const Table &lut, const Coefficients &coeff, Halide::Expr value)
{
  const Halide::Expr sample = interpolate_lut(lut, value);
  return Halide::select(lut(0) < 0.f, value, value < 1.f, sample, eval_exp(coeff, value));
}

template<typename Tables, typename Coefficients>
RGB apply_trc(const RGB &rgb, const Tables &luts, const Coefficients &coeff)
{
  RGB result;
  for(int c = 0; c < 3; c++)
  {
    const std::array<Halide::Expr, 3> fit = { coeff[3*c], coeff[3*c+1], coeff[3*c+2] };
    result[c] = trc(luts[c], fit, rgb[c]);
  }
  return result;
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
