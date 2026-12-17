/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
// absolute sensor coordinates use the descriptor's CFA, before the per-window shift
inline Halide::Expr bayer_color(Halide::Expr x, Halide::Expr y, Halide::Expr filters)
{
  const Halide::Expr shift = ((y & 7) * 2 + (x & 1)) * 2;
  return Halide::cast<int>((filters >> Halide::cast<uint32_t>(shift)) & 3);
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
