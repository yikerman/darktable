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

  Expr
  between (dt_develop_blend_mode_t first, dt_develop_blend_mode_t last) const
  {
    return id >= int (first) && id <= int (last);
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

static Expr
_bounded (Expr x)
{
  return clamp (x, 0.f, 1.f);
}

// 568e41788a src/develop/blends/blendif_raw.c:71-325
static Expr
_component (Expr a, Expr b, Expr m, const Mode &mode)
{
  const Expr x = _bounded (a), y = _bounded (b);
  const Expr high = 1.f - (1.f - 2.f * (x - .5f)) * (1.f - y);
  const Expr low = 2.f * x * y;
  const Expr light
      = select (mode == DEVELOP_BLEND_OVERLAY, select (x > .5f, high, low),
                mode == DEVELOP_BLEND_HARDLIGHT, select (y > .5f, high, low),
                mode == DEVELOP_BLEND_SOFTLIGHT,
                select (y > .5f, 1.f - (1.f - x) * (1.5f - y), x * (y + .5f)),
                mode == DEVELOP_BLEND_VIVIDLIGHT,
                select (y >= 1.f, 1.f, y <= 0.f, 0.f, y > .5f,
                        x / (2.f * (1.f - y)), 1.f - (1.f - x) / (2.f * y)),
                mode == DEVELOP_BLEND_LINEARLIGHT, x + 2.f * y - 1.f,
                select (y > .5f, max (x, 2.f * (y - .5f)), min (x, 2.f * y)));
  const Expr value = select (
      mode == DEVELOP_BLEND_LIGHTEN, max (a, b), mode == DEVELOP_BLEND_DARKEN,
      min (a, b), mode == DEVELOP_BLEND_MULTIPLY, a * b,
      mode == DEVELOP_BLEND_AVERAGE, .5f * (a + b), mode == DEVELOP_BLEND_ADD,
      a + b, mode == DEVELOP_BLEND_SUBTRACT, a + b - 1.f,
      mode == DEVELOP_BLEND_DIFFERENCE2, abs (a - b), b);
  return select (mode.between (DEVELOP_BLEND_OVERLAY, DEVELOP_BLEND_PINLIGHT),
                 _bounded (lerp (x, light, m * m)),
                 mode == DEVELOP_BLEND_SCREEN,
                 _bounded (lerp (x, 1.f - (1.f - x) * (1.f - y), m)),
                 mode.between (DEVELOP_BLEND_LIGHTEN, DEVELOP_BLEND_DIFFERENCE)
                     || mode == DEVELOP_BLEND_DIFFERENCE2
                     || mode == DEVELOP_BLEND_BOUNDED,
                 _bounded (lerp (a, value, m)), lerp (a, b, m));
}

class BlendRaw : public Generator<BlendRaw>
{
public:
  Images images;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr in = images.input (x, y, 0), out = images.processed (x, y, 0);
    const Expr reverse = images.reverse ();
    output (x, y, c)
        = _component (select (reverse, out, in), select (reverse, in, out),
                      images.mask (x, y, 0), images.mode ());
    images.input.dim (2).set_bounds (0, 1).set_stride (1);
    images.processed.dim (2).set_bounds (0, 1).set_stride (1);
    images.mask.dim (2).set_bounds (0, 1).set_stride (1);
    output.dim (2).set_bounds (0, 1).set_stride (1);
    output.bound (c, 0, 1).reorder (c, x, y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      output
          .vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
    output.specialize (images.flags == int (DEVELOP_BLEND_NORMAL2));
  }
};
}

HALIDE_REGISTER_GENERATOR (BlendRaw, dt_blend_raw)
HALIDE_REGISTER_GENERATOR (Blend<Scene>, dt_blend_scene)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
