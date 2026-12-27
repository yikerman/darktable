/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class ShadowsHighlights : public Generator<ShadowsHighlights>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, base{ "base" };
  Input<float> highlights{ "highlights" }, shadows{ "shadows" };
  Input<float> whitepoint{ "whitepoint" }, compress{ "compress" };
  Input<float> highlights_color{ "highlights_color" },
      shadows_color{ "shadows_color" };
  Input<int> unbound_mask{ "unbound_mask" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func lab;
    const auto white
        = [&] (Expr value) { return select (value > 0.f, whitepoint, 100.f); };
    const auto reciprocal = [] (Expr value)
      {
        const Expr sign
            = select ((reinterpret<uint32_t> (value) >> 31) != 0, -1.f, 1.f);
        return sign / max (abs (value), 1e-6f);
      };
    const Expr inverted = 100.f - base (x, y, 0);
    const Expr mask = strict_float (inverted / white (inverted));
    const Expr lightness = input (x, y, 0), w = white (lightness);
    // carry the distance to white across passes. recovering it from
    // rounded lightness loses the significant digits of the chroma gain
    lab (x, y) = Tuple (strict_float (lightness / w), input (x, y, 1),
                        input (x, y, 2), strict_float ((w - lightness) / w));

    const auto overlay = [&] (Expr amount, Expr correction, Expr transform)
      {
        const Expr strength = amount * amount;
        RDom pass (0, cast<int> (ceil (strength)));
        const Expr opacity = min (1.f, strength - pass) * transform;
        const Expr l = lab (x, y)[0], h = lab (x, y)[3];
        const Expr invert = (amount < 0.f) != (h < 0.f);
        const Expr m = select (invert, 1.f - mask, mask);
        const Expr b = select (unbound_mask != 0, m, clamp (m, 0.f, 1.f));
        const Expr high = l > .5f;
        const Expr distance = select (high, h, l);
        const Expr blend = 2.f * distance * select (high, 1.f - b, b);
        const Expr mixed = lerp (distance, blend, opacity);
        const Expr next = select (high, 1.f - mixed, mixed);
        const Expr next_h = select (high, mixed, 1.f - mixed);
        const Expr gain = next * reciprocal (l) * correction
                          + next_h * reciprocal (h) * (1.f - correction);
        lab (x, y) = Tuple (
            next, lerp (lab (x, y)[1], lab (x, y)[1] * gain, opacity),
            lerp (lab (x, y)[2], lab (x, y)[2] * gain, opacity), next_h);
      };
    overlay (highlights, highlights_color,
             clamp (1.f - mask / (1.f - compress), 0.f, 1.f));
    overlay (shadows, shadows_color,
             clamp ((mask - compress) / (1.f - compress), 0.f, 1.f));
    output (x, y, c) = mux (c, { 100.f * lab (x, y)[0], lab (x, y)[1],
                                 lab (x, y)[2], input (x, y, 3) });

    dt::interleaved_rgba (base);
    dt::interleaved_rgba (input);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        lab.compute_at (output, xi);
      }
    else
      {
        const int lanes = get_target ().natural_vector_size<float> ();
        output.vectorize (x, lanes, TailStrategy::GuardWithIf).parallel (y);
        lab.compute_at (output, x).vectorize (x, lanes,
                                              TailStrategy::GuardWithIf);
        for (int i = 0; i < 2; ++i)
          lab.update (i).vectorize (x, lanes, TailStrategy::GuardWithIf);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (ShadowsHighlights, dt_shadhi)
