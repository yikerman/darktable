/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gaussian.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class LabGaussian : public Generator<LabGaussian>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Gaussian filter;
  Input<int> unbound{ "unbound" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    Func src;
    src(x, y, c) = input(x, y, c);
    const Func blurred = filter.blur(get_target(), input, src, 4, dt::LabClamp{ unbound });
    output(x, y, c) = blurred(x, y, c);
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

class ShadowsHighlights : public Generator<ShadowsHighlights>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, base{ "base" };
  Input<float> highlights{ "highlights" }, shadows{ "shadows" }, whitepoint{ "whitepoint" };
  Input<float> compress{ "compress" };
  Input<float> highlights_color{ "highlights_color" }, shadows_color{ "shadows_color" };
  Input<uint32_t> flags{ "flags" };
  Input<int> unbound_mask{ "unbound_mask" };
  Input<float> low{ "low" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    Func lab;
    const auto normalize = [&](Expr lightness) {
      // multiplying by .01 can move exact white below 1 and amplify chroma through 1/(1-L)
      const Expr l = strict_float(lightness / 100.f);
      return select(l > 0.f, l / whitepoint, l);
    };
    const auto reciprocal = [&](Expr value) {
      return select(value < 0.f, -1.f, 1.f) / max(abs(value), low);
    };
    const Expr mask = normalize(100.f - base(x, y, 0));
    lab(x, y) = Tuple(normalize(input(x, y, 0)), input(x, y, 1), input(x, y, 2));

    // each group of three flags controls the L, a and b limits, shadows first
    const Expr highlight_limits = flags >> 3;
    const auto overlay = [&](Expr amount, Expr correction, Expr transform, Expr limits) {
      const Expr strength = amount * amount;
      RDom pass(0, cast<int>(ceil(strength)));
      const Expr opacity = min(1.f, strength - pass) * transform;
      // both passes use the highlight limit for the incoming lightness
      const Expr l = select((highlight_limits & 1) != 0, lab(x, y)[0], clamp(lab(x, y)[0], 0.f, 1.f));
      const Expr invert = (amount < 0.f) != (l > 1.f);
      const Expr m = select(invert, 1.f - mask, mask);
      const Expr b = select(unbound_mask != 0, m, clamp(m, 0.f, 1.f));
      const Expr blend = select(l > .5f, 1.f - 2.f * (1.f - l) * (1.f - b), 2.f * l * b);
      const Expr mixed = lerp(l, blend, opacity);
      const Expr next = select((limits & 1) != 0, mixed, clamp(mixed, 0.f, 1.f));
      const Expr gain = next * reciprocal(l) * correction
                        + (1.f - next) * reciprocal(1.f - l) * (1.f - correction);
      const auto chroma = [&](int channel) {
        const Expr value = lab(x, y)[channel];
        const Expr adjusted = lerp(value, value * gain, opacity);
        return select((limits & (1 << channel)) != 0, adjusted, clamp(adjusted, -128.f, 128.f));
      };
      lab(x, y) = Tuple(next, chroma(1), chroma(2));
    };
    overlay(-highlights, highlights_color, clamp(1.f - mask / (1.f - compress), 0.f, 1.f), highlight_limits);
    overlay(shadows, shadows_color, clamp((mask - compress) / (1.f - compress), 0.f, 1.f), flags);
    output(x, y, c) = mux(c, { 100.f * lab(x, y)[0], lab(x, y)[1], lab(x, y)[2], base(x, y, 3) });

    dt::interleaved_rgba(input);
    dt::interleaved_rgba(base);
    dt::interleaved_rgba(output);
    output.bound(c, 0, 4).reorder(c, x, y).unroll(c);
    if(get_target().has_gpu_feature())
    {
      Var xi, yi;
      output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      lab.compute_at(output, xi);
    }
    else
    {
      const int lanes = get_target().natural_vector_size<float>();
      output.vectorize(x, lanes, TailStrategy::GuardWithIf).parallel(y);
      lab.compute_at(output, x).vectorize(x, lanes, TailStrategy::GuardWithIf);
      for(int i = 0; i < 2; i++)
        lab.update(i).vectorize(x, lanes, TailStrategy::GuardWithIf);
    }
  }
};
}

HALIDE_REGISTER_GENERATOR(LabGaussian, dt_gaussian_lab)
HALIDE_REGISTER_GENERATOR(ShadowsHighlights, dt_shadhi)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
