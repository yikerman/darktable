/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class SplitToning : public Generator<SplitToning>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> low{ "low" }, high{ "high" };
  Input<float> shadow_hue{ "shadow_hue" },
      shadow_saturation{ "shadow_saturation" };
  Input<float> highlight_hue{ "highlight_hue" },
      highlight_saturation{ "highlight_saturation" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr r = input (x, y, 0), g = input (x, y, 1), b = input (x, y, 2);
    const Expr lightness = .5f * (max (r, g, b) + min (r, g, b));
    const Expr shadow = lightness < low;
    const Expr distance = select (shadow, low - lightness, lightness - high);
    const Expr weight = clamp (2.f * distance, 0.f, 1.f);
    const dt::RGB tone = dt::hsl_to_rgb (
        select (shadow, shadow_hue, highlight_hue),
        select (shadow, shadow_saturation, highlight_saturation), lightness);
    const Expr original = input (x, y, c);
    const Expr color = mux (c, { tone[0], tone[1], tone[2], 0.f });
    output (x, y, c)
        = select (c < 3 && distance > 0.f,
                  clamp (lerp (original, color, weight), 0.f, 1.f), original);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (SplitToning, dt_splittoning)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
