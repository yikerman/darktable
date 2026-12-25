/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
// the piecewise linear 2^-x approximation in common/math.h defines the weights
inline Halide::Expr
denoise_weight (Halide::Expr distance)
{
  using namespace Halide;
  const Expr bits = 0x3f800000 - cast<int> (min (distance, 127.f) * 0x800000);
  return reinterpret<float> (select (bits >= 0x800000, bits, 0));
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
