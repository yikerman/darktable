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

constexpr float tau = 6.283185307179586f;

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

  Expr
  polar () const
  {
    return between (DEVELOP_BLEND_CHROMATICITY, DEVELOP_BLEND_COLOR)
           || *this == DEVELOP_BLEND_COLORADJUST;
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

static Expr
_bounded (Expr x)
{
  return clamp (x, 0.f, 1.f);
}

// shared by a raw sample, each display RGB channel and normalized Lab
// lightness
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
      mode == DEVELOP_BLEND_DIFFERENCE || mode == DEVELOP_BLEND_DIFFERENCE2,
      abs (a - b), b);
  return select (mode.between (DEVELOP_BLEND_OVERLAY, DEVELOP_BLEND_PINLIGHT),
                 _bounded (lerp (x, light, m * m)),
                 mode == DEVELOP_BLEND_SCREEN,
                 _bounded (lerp (x, 1.f - (1.f - x) * (1.f - y), m)),
                 mode.between (DEVELOP_BLEND_LIGHTEN, DEVELOP_BLEND_DIFFERENCE)
                     || mode == DEVELOP_BLEND_DIFFERENCE2
                     || mode == DEVELOP_BLEND_BOUNDED,
                 _bounded (lerp (a, value, m)), lerp (a, b, m));
}

static Expr
_blend_hue (Expr a, Expr b, Expr m)
{
  // take the shorter arc, preserving the direction for antipodal hues
  const Expr d = b - a;
  const Expr arc = select (abs (d) > .5f, d - select (d > 0.f, 1.f, -1.f), d);
  const Expr h = a + arc * m;
  return h - floor (h);
}

static RGB
_hsl (RGB a, RGB b, Expr m, const Mode &mode)
{
  for (int i = 0; i < 3; i++)
    {
      a[i] = _bounded (a[i]);
      b[i] = _bounded (b[i]);
    }
  const RGB u = dt::blend_hsl (a), v = dt::blend_hsl (b);
  const Expr h = select (mode == DEVELOP_BLEND_LIGHTNESS
                             || mode == DEVELOP_BLEND_CHROMATICITY,
                         u[0], _blend_hue (u[0], v[0], m));
  const Expr s
      = select (mode == DEVELOP_BLEND_LIGHTNESS || mode == DEVELOP_BLEND_HUE,
                u[1], lerp (u[1], v[1], m));
  const Expr l = select (mode == DEVELOP_BLEND_LIGHTNESS, lerp (u[2], v[2], m),
                         mode == DEVELOP_BLEND_COLORADJUST, v[2], u[2]);
  return dt::hsl_to_rgb (h, s, l);
}

static RGB
_hsv (const RGB &a, const RGB &b, Expr m, const Mode &mode)
{
  const RGB u = dt::rgb_to_hsv (a), v = dt::rgb_to_hsv (b);
  const Expr x = lerp (u[1] * cos (tau * u[0]), v[1] * cos (tau * v[0]), m);
  const Expr y = lerp (u[1] * sin (tau * u[0]), v[1] * sin (tau * v[0]), m);
  const Expr hue = atan2 (y, x) / tau;
  const Expr color = mode == DEVELOP_BLEND_HSV_COLOR;
  const Expr h = select (color, select (hue < 0.f, hue + 1.f, hue), u[0]);
  const Expr s = select (color, sqrt (x * x + y * y), u[1]);
  const Expr v_out = select (color, u[2], lerp (u[2], v[2], m));
  return dt::hsv_to_rgb ({ dt::blend_hue_sector (h), s, v_out });
}

struct Display
{
  RGB
  operator() (const RGB &a, const RGB &b, Expr m, const Mode &mode) const
  {
    const RGB hsl = _hsl (a, b, m, mode), hsv = _hsv (a, b, m, mode);
    RGB result;
    for (int i = 0; i < 3; i++)
      result[i] = select (
          mode.between (DEVELOP_BLEND_HSV_VALUE, DEVELOP_BLEND_HSV_COLOR),
          hsv[i], mode.polar () || mode == DEVELOP_BLEND_LIGHTNESS,
          _bounded (hsl[i]),
          mode.between (DEVELOP_BLEND_RGB_R, DEVELOP_BLEND_RGB_B),
          select (mode.id - int (DEVELOP_BLEND_RGB_R) == i,
                  lerp (a[i], b[i], m), a[i]),
          _component (a[i], b[i], m, mode));
    return result;
  }
};

static RGB
_lch (RGB a, RGB b, Expr m, const Mode &mode)
{
  for (int i = 0; i < 3; i++)
    {
      a[i] = clamp (a[i], i ? -1.f : 0.f, 1.f);
      b[i] = clamp (b[i], i ? -1.f : 0.f, 1.f);
    }
  const RGB u = dt::blend_lch (a), v = dt::blend_lch (b);
  // two atan2 roundings can put an exact half turn on the opposite arc
  const Expr opposite
      = a[1] * b[2] == a[2] * b[1] && a[1] * b[1] + a[2] * b[2] < 0.f;
  const Expr c
      = select (mode == DEVELOP_BLEND_HUE, u[1], lerp (u[1], v[1], m));
  const Expr h = tau
                 * select (mode == DEVELOP_BLEND_CHROMATICITY, u[2], opposite,
                           lerp (u[2], v[2], m), _blend_hue (u[2], v[2], m));
  return { select (mode == DEVELOP_BLEND_COLORADJUST, v[0], u[0]), c * cos (h),
           c * sin (h) };
}

struct Lab
{
  RGB
  operator() (RGB a, RGB b, Expr m, const Mode &mode) const
  {
    constexpr float scale[] = { 100.f, 128.f, 128.f };
    for (int i = 0; i < 3; i++)
      {
        a[i] *= 1.f / scale[i];
        b[i] *= 1.f / scale[i];
      }
    const RGB lch = _lch (a, b, m, mode);
    const Expr difference = max (abs (a[0] - b[0]), .5f * abs (a[1] - b[1]),
                                 .5f * abs (a[2] - b[2]));
    const Expr legacy_difference = mode == DEVELOP_BLEND_DIFFERENCE;
    const Expr lightness = _component (
        select (legacy_difference, _bounded (a[0]), a[0]),
        select (legacy_difference, _bounded (b[0]), b[0]), m, mode);
    const Expr light
        = mode.between (DEVELOP_BLEND_OVERLAY, DEVELOP_BLEND_LINEARLIGHT);
    const Expr weight = select (light, m * m, m);

    RGB result;
    result[0] = select (
        mode.polar (), lch[0], mode == DEVELOP_BLEND_DIFFERENCE2,
        _bounded (lerp (a[0], difference, m)), mode == DEVELOP_BLEND_LIGHTNESS,
        _bounded (lightness),
        mode == DEVELOP_BLEND_LAB_COLOR
            || mode.between (DEVELOP_BLEND_LAB_A, DEVELOP_BLEND_LAB_B),
        a[0], lightness);
    for (int i = 1; i < 3; i++)
      {
        const Expr u = a[i], v = b[i];
        const Expr x = clamp (u + 1.f, 0.f, 2.f),
                   y = clamp (v + 1.f, 0.f, 2.f);
        const Expr sum
            = select (mode == DEVELOP_BLEND_SCREEN, .5f, 1.f) * (u + v);
        const Expr color = select (
            mode.polar (), lch[i],
            mode == DEVELOP_BLEND_LIGHTEN || mode == DEVELOP_BLEND_DARKEN,
            lerp (u, .5f * (u + v), abs (lightness - a[0])),
            mode == DEVELOP_BLEND_MULTIPLY || mode == DEVELOP_BLEND_SCREEN
                || light,
            lerp (u, sum * lightness / max (a[0], .01f), weight),
            mode == DEVELOP_BLEND_AVERAGE, lerp (u, .5f * (u + v), m),
            mode == DEVELOP_BLEND_ADD || mode == DEVELOP_BLEND_SUBTRACT,
            lerp (u, u + v, m), legacy_difference,
            lerp (x, abs (x - y), m) - 1.f, mode == DEVELOP_BLEND_DIFFERENCE2,
            0.f,
            mode == DEVELOP_BLEND_PINLIGHT || mode == DEVELOP_BLEND_LIGHTNESS,
            u, lerp (u, v, m));
        const Expr bounded
            = mode.between (DEVELOP_BLEND_LIGHTEN, DEVELOP_BLEND_COLOR)
              || mode == DEVELOP_BLEND_COLORADJUST
              || mode == DEVELOP_BLEND_BOUNDED;
        result[i] = select (
            bounded, clamp (color, -1.f, 1.f),
            mode == DEVELOP_BLEND_LAB_LIGHTNESS
                || (mode.between (DEVELOP_BLEND_LAB_L, DEVELOP_BLEND_LAB_B)
                    && mode.id - int (DEVELOP_BLEND_LAB_L) != i),
            u, color);
      }
    for (int i = 0; i < 3; i++)
      result[i] *= scale[i];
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

HALIDE_REGISTER_GENERATOR (Blend<Scene>, dt_blend_scene)
HALIDE_REGISTER_GENERATOR (Blend<Display>, dt_blend_display)
HALIDE_REGISTER_GENERATOR (Blend<Lab>, dt_blend_lab)
HALIDE_REGISTER_GENERATOR (BlendRaw, dt_blend_raw)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
