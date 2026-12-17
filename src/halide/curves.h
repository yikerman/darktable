/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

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
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
