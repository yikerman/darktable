/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "warp.h"

namespace
{
using namespace Halide;

class Overlay : public Generator<Overlay>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, layer{ "layer" };
  Input<float> tx{ "tx" }, ty{ "ty" }, cx{ "cx" }, cy{ "cy" };
  Input<float> ca{ "ca" }, sa{ "sa" }, sx{ "sx" }, sy{ "sy" },
      opacity{ "opacity" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr dx = x - tx - cx, dy = y - ty - cy;
    // the integer tap and its fractional weight need the same rounding
    const Expr u = strict_float ((ca * dx + sa * dy + cx) * sx);
    const Expr v = strict_float ((ca * dy - sa * dx + cy) * sy);

    // coverage falls from one at the outer pixel centers to zero one pixel
    // beyond
    const auto coverage = [] (Expr p, Expr extent)
      { return clamp (min (p + 1.f, extent - p), 0.f, 1.f); };
    const Expr i = u + layer.dim (0).min (), j = v + layer.dim (1).min ();
    const Expr matte = dt::warp (layer, i, j, 3, 2, cast<bool> (0));
    const Expr alpha = coverage (u, layer.dim (0).extent ())
                       * coverage (v, layer.dim (1).extent ())
                       * clamp (matte, 0.f, 1.f) * opacity;
    const Expr color = dt::warp (layer, i, j, c, 2, cast<bool> (0));
    const Expr base = input (x, y, c);
    output (x, y, c)
        = select (c == 3, base, (1.f - alpha) * base + alpha * color);

    dt::interleaved_rgba (layer);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class CairoOver : public Generator<CairoOver>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<uint32_t, 2>> layer{ "layer" };
  Input<float> opacity{ "opacity" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // Cairo ARGB32 stores premultiplied color in native-endian words
    const Expr argb = layer (x, y);
    const Expr rgb = mux (c, { argb >> 16, argb >> 8, argb }) & 255;
    const Expr alpha = cast<float> (argb >> 24) * (opacity / 255.f);
    const Expr base = input (x, y, c);
    output (x, y, c) = select (c == 3, base,
                               (1.f - alpha) * base
                                   + cast<float> (rgb) * (opacity / 255.f));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Overlay, dt_overlay)
HALIDE_REGISTER_GENERATOR (CairoOver, dt_cairo_over)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
