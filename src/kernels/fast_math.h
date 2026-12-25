/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
// dt_fast_expf defines a response curve used by several filters
inline Halide::Expr
approx_exp (Halide::Expr x)
{
  using namespace Halide;
  constexpr int one = 0x3f800000, e = 0x402df854;
  return reinterpret<float> (cast<int> (max (0.f, one + x * (e - one))));
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
