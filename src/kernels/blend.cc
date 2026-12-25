/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "blend_color.h"
#include "ir/blend_mode.h"
#include "pointwise.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;
using dt::RGB;

struct Mode
{
  Expr id;

  Expr
  operator== (dt_develop_blend_mode_t value) const
  {
    return id == int (value);
  }
};

struct Scene
{
  GeneratorInput<float> gain{ "gain" };

  RGB
  operator() (const RGB &a, const RGB &b, Expr m, const Mode &mode) const
  {
    constexpr int euclidean = 5; // DT_RGB_NORM_NORM
    const Expr norm_a = max (dt::rgb_norm (a, euclidean, 0.f), 1e-6f);
    const Expr norm_b = max (dt::rgb_norm (b, euclidean, 0.f), 1e-6f);
    RGB result;
    for (int i = 0; i < 3; i++)
      {
        const Expr u = a[i], v = b[i];
        const Expr value = select (
            mode == DEVELOP_BLEND_MULTIPLY, u * v * gain,
            mode == DEVELOP_BLEND_AVERAGE, .5f * (u + v),
            mode == DEVELOP_BLEND_ADD, u + gain * v,
            mode == DEVELOP_BLEND_SUBTRACT, max (u - gain * v, 0.f),
            mode == DEVELOP_BLEND_SUBTRACT_INVERSE, max (v - gain * u, 0.f),
            mode == DEVELOP_BLEND_DIFFERENCE
                || mode == DEVELOP_BLEND_DIFFERENCE2,
            abs (u - v), mode == DEVELOP_BLEND_DIVIDE,
            u / max (gain * v, 1e-6f), mode == DEVELOP_BLEND_DIVIDE_INVERSE,
            v / max (gain * u, 1e-6f), mode == DEVELOP_BLEND_LIGHTNESS,
            u * norm_b / norm_a, mode == DEVELOP_BLEND_CHROMATICITY,
            v * norm_a / norm_b, mode == DEVELOP_BLEND_GEOMETRIC_MEAN,
            sqrt (max (u * v, 0.f)), mode == DEVELOP_BLEND_HARMONIC_MEAN,
            2.f * u * v / (max (u, 5e-7f) + max (v, 5e-7f)), v);
        const Expr channel = mode.id - int (DEVELOP_BLEND_RGB_R);
        result[i] = select (channel >= 0 && channel < 3,
                            select (channel == i, lerp (u, gain * v, m), u),
                            lerp (u, value, m));
      }
    return result;
  }
};

struct Images
{
  GeneratorInput<Buffer<float, 3>> input{ "input" }, processed{ "processed" },
      mask{ "mask" };
  GeneratorInput<uint32_t> flags{ "flags" };

  Mode
  mode () const
  {
    return { cast<int> (flags & DEVELOP_BLEND_MODE_MASK) };
  }
  Expr
  reverse () const
  {
    return (flags & Expr (uint32_t (DEVELOP_BLEND_REVERSE))) != 0;
  }
};

template <typename Operator> class Blend : public Generator<Blend<Operator>>
{
public:
  Images images;
  Operator blend;
  GeneratorInput<int> keep_alpha{ "keep_alpha" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Mode mode = images.mode ();
    const Expr reverse = images.reverse ();
    const Expr m = images.mask (x, y, 0);
    RGB a, b;
    for (int i = 0; i < 3; i++)
      {
        const Expr in = images.input (x, y, i),
                   out = images.processed (x, y, i);
        a[i] = select (reverse, out, in);
        b[i] = select (reverse, in, out);
      }
    const RGB result = blend (a, b, m, mode);
    // a displayed mask belongs to the original input even in reverse order
    const Expr alpha = select (keep_alpha != 0, images.input (x, y, 3), m);
    output (x, y, c) = mux (c, { result[0], result[1], result[2], alpha });
    images.mask.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (images.processed);
    dt::schedule_rgba (this->get_target (), images.input, output, x, y, c);
    // avoid evaluating the color conversions in unselected branches of select
    output.specialize (images.flags == int (DEVELOP_BLEND_NORMAL2));
  }
};
}

HALIDE_REGISTER_GENERATOR (Blend<Scene>, dt_blend_scene)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
