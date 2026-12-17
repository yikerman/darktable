/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "curves.h"

namespace dt
{
template<typename Weights>
Halide::Expr luminance(const RGB &rgb, const Weights &weights)
{
  return rgb[0] * weights[0] + rgb[1] * weights[1] + rgb[2] * weights[2];
}

// norm ids follow dt_iop_rgb_norms_t in common/rgb_norms.h
inline Halide::Expr rgb_norm(const RGB &rgb, Halide::Expr method, Halide::Expr luma)
{
  using namespace Halide;
  const Expr r = rgb[0], g = rgb[1], b = rgb[2];
  const Expr sum = r + g + b;
  const Expr square = r * r + g * g + b * b;
  const Expr cube = r * r * r + g * g * g + b * b * b;
  return select(method == 1, luma,
                method == 2, max(r, max(g, b)),
                method == 4, sum,
                method == 5, sqrt(square),
                method == 6, select(square != 0.f, cube / square, 0.f),
                sum / 3.f);
}

struct LinearLuminance
{
  Halide::GeneratorInput<float[3]> weights{ "weights" };

  Halide::Expr operator()(const RGB &rgb) const
  {
    return luminance(rgb, weights);
  }
};

struct RGBNorm
{
  Halide::GeneratorInput<int> method{ "method" };
  LinearLuminance luma;

  Halide::Expr operator()(const RGB &rgb) const
  {
    return rgb_norm(rgb, method, luma(rgb));
  }
};

struct TRCLuminance
{
  Halide::GeneratorInput<float[3]> weights{ "weights" };
  Halide::GeneratorInput<Halide::Buffer<float, 1>[3]> luts{ "luts" };
  Halide::GeneratorInput<float[9]> coeff{ "coeff" };

  Halide::Expr operator()(const RGB &rgb) const
  {
    return luminance(apply_trc(rgb, luts, coeff), weights);
  }
};
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
