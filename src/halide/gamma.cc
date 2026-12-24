/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "../develop/display_mask.h"
#include "blend_color.h"
#include "jzazbz.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Gamma : public Generator<Gamma>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> clip{ "clip" }, marks{ "marks" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    // the fourth channel carries a mask until delivery
    const Expr value = input(x, y, c);
    output(x, y, c) = select(c == 3, select(marks != 0, value, 1.f), clip != 0, clamp(value, 0.f, 1.f), value);
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

class GammaView : public Generator<GammaView>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> channel{ "channel" }, overlay{ "overlay" };
  Input<float> mix{ "mix" };
  Input<float[9]> to_rgb{ "to_rgb" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr value = input(x, y, 1);
    const Expr a = clamp(value * 256.f - 128.f, -56.f, 56.f);
    const Expr b = clamp(value * 256.f - 128.f, -65.f, 65.f);
    const Expr lab_a = channel == DT_DEV_PIXELPIPE_DISPLAY_a;
    const Expr lab_b = channel == DT_DEV_PIXELPIPE_DISPLAY_b;
    const Expr lch_h = channel == DT_DEV_PIXELPIPE_DISPLAY_LCH_h;
    const Expr jz_h = channel == DT_DEV_PIXELPIPE_DISPLAY_JzCzhz_hz;
    const Expr hue = value * 6.283185307179586f;
    const Expr u = cos(hue), v = sin(hue);
    const dt::RGB lab = {
      select(lab_a, 79.f - a * (11.f / 56.f), lab_b, 60.f + b * (2.f / 65.f), 65.f),
      select(lab_a, a, lab_b, 0.f, 37.f * u),
      select(lab_b, b, lab_a, 0.f, 37.f * v)
    };
    dt::RGB xyz = dt::lab_to_xyz(lab);
    const dt::RGB d65 = dt::jzazbz_to_xyz({ .011f, .01f * u, .01f * v });
    for(int i = 0; i < 3; i++) xyz[i] = select(jz_h, d65[i], xyz[i]);
    const dt::RGB rgb = dt::transform(to_rgb, xyz);
    const Expr normalized = .75f * mux(c, { rgb[0], rgb[1], rgb[2] }) / max(rgb[0], rgb[1], rgb[2]);
    const dt::RGB hsl = dt::hsl_to_rgb(dt::blend_hue_sector(value), .5f, .5f);

    const Expr mask = input(x, y, 3);
    const Expr luma = .30f * input(x, y, 0) + .59f * value + .11f * input(x, y, 2);
    const Expr chroma = channel == DT_DEV_PIXELPIPE_DISPLAY_LCH_C
                     || channel == DT_DEV_PIXELPIPE_DISPLAY_HSL_S
                     || channel == DT_DEV_PIXELPIPE_DISPLAY_JzCzhz_Cz;
    const Expr pixel = select(
      channel == DT_DEV_PIXELPIPE_DISPLAY_MASK, lerp(luma, mask, mix),
      lab_a || lab_b || lch_h || jz_h, normalized,
      channel == DT_DEV_PIXELPIPE_DISPLAY_R, select(c == 0, value, 0.f),
      channel == DT_DEV_PIXELPIPE_DISPLAY_G, select(c == 1, value, 0.f),
      channel == DT_DEV_PIXELPIPE_DISPLAY_B, select(c == 2, value, 0.f),
      chroma, select(c == 1, .5f * (1.f - value), .5f),
      channel == DT_DEV_PIXELPIPE_DISPLAY_HSL_H, mux(c, { hsl[0], hsl[1], hsl[2] }), value);
    const Expr alpha = select(overlay != 0, mask, 0.f);
    const Expr yellow = select(c == 2, 0.f, 1.f);
    output(x, y, c) = select(c == 3, 1.f, dt::encode_srgb(pixel) * (1.f - alpha) + yellow * alpha);
    dt::schedule_rgba(get_target(), input, output, x, y, c);
    output.specialize(channel == DT_DEV_PIXELPIPE_DISPLAY_MASK);
    output.specialize(channel == DT_DEV_PIXELPIPE_DISPLAY_GRAY);
    output.specialize(jz_h);
  }
};
}

HALIDE_REGISTER_GENERATOR(Gamma, dt_gamma)
HALIDE_REGISTER_GENERATOR(GammaView, dt_gamma_view)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
