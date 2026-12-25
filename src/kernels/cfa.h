/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include <Halide.h>

namespace dt
{
// absolute sensor coordinates use the descriptor's CFA, before the per-window
// shift
inline Halide::Expr
bayer_color (Halide::Expr x, Halide::Expr y, Halide::Expr filters)
{
  const Halide::Expr shift = ((y & 7) * 2 + (x & 1)) * 2;
  return Halide::cast<int> ((filters >> Halide::cast<uint32_t> (shift)) & 3);
}

struct Sensor
{
  Halide::GeneratorInput<uint32_t> filters{ "filters" };
  Halide::GeneratorInput<uint32_t[3]> xtrans{ "xtrans" };

  Halide::Expr
  color (Halide::Expr x, Halide::Expr y) const
  {
    using namespace Halide;
    // two rows of the 6x6 pattern fit into one scalar
    const Expr word = mux ((y % 6) / 2, { xtrans[0], xtrans[1], xtrans[2] });
    const Expr shift = cast<uint32_t> (((y & 1) * 6 + x % 6) * 2);
    return select (filters == 9, cast<int> ((word >> shift) & 3),
                   dt::bayer_color (x, y, filters));
  }
};

// the outermost row and column weight every available neighbor equally
inline Halide::Expr
vng_linear (Halide::Func raw, Halide::Func color, Halide::Func edge,
            Halide::Expr x, Halide::Expr y, Halide::Expr c)
{
  using namespace Halide;
  Expr sum = 0.f, norm = 0.f;
  for (int j = -1; j <= 1; j++)
    for (int i = -1; i <= 1; i++)
      {
        const Expr present
            = edge (x + i, y + j) >= 0 && color (x + i, y + j) == c;
        const Expr w
            = select (!present, 0.f, edge (x, y) == 0 || (i && j), 1.f, 2.f);
        sum += w * raw (x + i, y + j);
        norm += w;
      }
  return select (color (x, y) == c || norm == 0.f, raw (x, y),
                 sum / max (1.f, norm));
}
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
