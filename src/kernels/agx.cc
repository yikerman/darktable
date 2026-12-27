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
using dt::RGB;

constexpr float epsilon = 1e-6f;
constexpr float ln2 = .6931471805599453f;

static Expr
_sanitize (Expr v)
{
  return clamp (v, -1e6f, 1e6f);
}

static RGB
_compress_into_gamut (RGB v)
{
  // the luminance weights sum to one, so the opponent's luminance is max(v) -
  // Y and max(opponent) - Y(opponent) + Y reduces to 2Y - min(v)
  const Expr Y = .2658180370250449f * v[0] + .59846986045365f * v[1]
                 + .1357121025213052f * v[2];
  const Expr low = min (v[0], min (v[1], v[2]));
  const Expr compensated = 2.f * Y - low;
  const Expr offset = max (-low, 0.f);
  const Expr shifted = compensated + offset;
  const Expr ratio = select (shifted > compensated && shifted > epsilon,
                             compensated / shifted, 1.f);
  for (auto &value : v)
    value = (value + offset) * ratio;
  return v;
}

static RGB
_linear_hsv (RGB v)
{
  // a device can flush the reciprocals of high and delta to zero.
  // a power of two leaves hue and saturation unchanged
  const Expr large = max (v[0], v[1], v[2]) >= 0x1p125f;
  for (auto &value : v)
    value = select (large, .125f * value, value);
  auto hsv = dt::rgb_to_hsv (v);
  hsv[2] = select (large, 8.f * hsv[2], hsv[2]);
  return hsv;
}

static Expr
_lerp_hue (Expr original, Expr processed, Expr mix)
{
  // interpolate along the shorter arc, wrapping red at 0 and 1
  const Expr delta = processed - original;
  const Expr hue = fma (1.f - mix, delta - round (delta), original);
  return hue - floor (hue);
}

static Expr
_sigmoid (Expr x, Expr scale, Expr power)
{
  const Expr t = x / scale;
  return scale * t / pow (1.f + pow (t, power), 1.f / power);
}

class AgX : public Generator<AgX>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> to_base{ "to_base" }, to_rendering{ "to_rendering" },
      to_pipe{ "to_pipe" };
  Input<float[3]> luminance{ "luminance" };
  Input<int> neutral_axis{ "neutral_axis" };
  Input<float> black_ev{ "black_ev" }, range_ev{ "range_ev" },
      gamma{ "gamma" };
  Input<float> slope{ "slope" }, intercept{ "intercept" }, black{ "black" },
      white{ "white" };
  Input<float> toe_x{ "toe_x" }, toe_y{ "toe_y" }, toe_scale{ "toe_scale" },
      toe_power{ "toe_power" };
  Input<float> toe_asymptote{ "toe_asymptote" },
      shoulder_asymptote{ "shoulder_asymptote" };
  Input<int> convex_toe{ "convex_toe" };
  Input<float> toe_coeff{ "toe_coeff" }, toe_exponent{ "toe_exponent" };
  Input<float> shoulder_x{ "shoulder_x" }, shoulder_y{ "shoulder_y" };
  Input<float> shoulder_scale{ "shoulder_scale" },
      shoulder_power{ "shoulder_power" };
  Input<int> concave_shoulder{ "concave_shoulder" };
  Input<float> shoulder_coeff{ "shoulder_coeff" },
      shoulder_exponent{ "shoulder_exponent" };
  Input<int> look_tuned{ "look_tuned" };
  Input<float> look_slope{ "look_slope" }, lift{ "lift" }, power{ "power" };
  Input<float> look_limit{ "look_limit" }, linear_limit{ "linear_limit" };
  Input<float> saturation{ "saturation" }, preserve_hue{ "preserve_hue" };
  Input<float> headroom{ "headroom" }, purity{ "purity" },
      log_min{ "log_min" };
  Input<float> pivot_x{ "pivot_x" }, pivot_y{ "pivot_y" };
  Input<float> hdr_toe{ "hdr_toe" }, hdr_shoulder{ "hdr_shoulder" };
  Output<Buffer<float, 3>> output{ "output" };

  Expr
  curve (Expr value)
  {
    const Expr ev = log (max (value / .18f, epsilon)) / ln2;
    const Expr x = clamp ((ev - black_ev) / range_ev, 0.f, 1.f);
    const Expr toe = x < toe_x;
    const Expr shoulder = x > shoulder_x;
    const Expr dx = x - select (toe, toe_x, shoulder_x);
    const Expr scale = select (toe, toe_scale, shoulder_scale);
    const Expr p = select (toe, toe_power, shoulder_power);
    const Expr t = slope * dx / scale;
    const Expr u = pow (select (t > 1.f, 1.f / t, max (0.f, t)), p);
    const Expr q = 1.f / p;
    const Expr factor = pow (1.f + u, -q);
    // far into the toe, subtracting two nearly equal values before gamma
    // can erase the whole signal. expand 1 - (1 + u)^(-q) about zero
    const Expr tail
        = select ((q + 1.f) * u < .001f, q * u * (1.f - .5f * (q + 1.f) * u),
                  1.f - factor);
    const Expr y = select (
        t > 1.f,
        select (toe, toe_asymptote, shoulder_asymptote) - scale * tail,
        select (toe, toe_y, shoulder_y) + slope * dx * factor);
    const Expr fallback = select (toe, convex_toe, concave_shoulder) != 0;
    const Expr rise
        = max (0.f, select (toe, toe_coeff, shoulder_coeff)
                        * pow (select (toe, x, 1.f - x),
                               select (toe, toe_exponent, shoulder_exponent)));
    // a shallow fallback subtracts nearly all of white. expand exp(v) - 1
    // around the join before a small gamma magnifies the rounding
    const Expr ratio = select (x < 1.f, (1.f - x) / (1.f - shoulder_x), 1.f);
    const Expr v = shoulder_exponent * log (ratio);
    const Expr high = select (
        x == 1.f, white, v > -.001f && white - shoulder_y > epsilon,
        shoulder_y - (white - shoulder_y) * v * (1.f + .5f * v), white - rise);
    const Expr end = select (fallback, select (toe, black + rise, high), y);
    // at black the tail cancels its asymptote. gamma below one makes
    // even a few residual bits visible
    return select (x == 0.f, black,
                   clamp (select (toe || shoulder, end, slope * x + intercept),
                          black, white));
  }

  RGB
  look (const RGB &v)
  {
    RGB adjusted;
    for (int i = 0; i < 3; i++)
      {
        const Expr x = look_slope * (v[i] + lift) / (1.f + lift);
        adjusted[i] = select (x > 0.f, min (look_limit, pow (x, power)), x);
      }
    const Expr Y = adjusted[0] * luminance[0] + adjusted[1] * luminance[1]
                   + adjusted[2] * luminance[2];
    for (int i = 0; i < 3; i++)
      adjusted[i]
          = select (look_tuned != 0, Y + saturation * (adjusted[i] - Y), v[i]);
    return adjusted;
  }

  Expr
  darken (Expr x)
  {
    const Expr log_x
        = clamp (1.f - log (max (x, 1e-12f)) / (ln2 * log_min), 0.f, 1.f);
    const Expr u = log_x - pivot_x;
    const Expr log_y = pivot_y
                       + select (u < 0.f, _sigmoid (u, hdr_toe, 3.f),
                                 hdr_shoulder * u / (hdr_shoulder + u));
    return select (x > 0.f, exp (ln2 * log_min * (1.f - log_y)), 0.f);
  }

  RGB
  tone_map (const RGB &v)
  {
    RGB linear = look ({ curve (v[0]), curve (v[1]), curve (v[2]) });
    for (auto &value : linear)
      value = min (linear_limit, pow (max (value, 0.f), gamma));

    const RGB before = _linear_hsv (linear);
    RGB after = dt::rgb_to_hsv (
        { darken (linear[0]), darken (linear[1]), darken (linear[2]) });
    after[0] = _lerp_hue (before[0], after[0], 1.f - purity);
    after[1] = before[1] + purity * (after[1] - before[1]);
    const RGB hdr = dt::hsv_to_rgb (after);
    for (int i = 0; i < 3; i++)
      linear[i] = select (headroom > 1.f, headroom * hdr[i], linear[i]);

    RGB hsv = _linear_hsv (linear);
    hsv[0] = _lerp_hue (dt::rgb_to_hsv (v)[0], hsv[0], preserve_hue);
    const RGB restored = dt::hsv_to_rgb (hsv);
    for (int i = 0; i < 3; i++)
      linear[i] = select (preserve_hue != 0.f, restored[i], linear[i]);
    return linear;
  }

  void
  generate ()
  {
    Var x, y, c;
    const Expr sx = get_target ().has_gpu_feature ()
                        ? Expr (x)
                        : min (x, input.dim (0).max ());
    const RGB rgb
        = { _sanitize (input (sx, y, 0)), _sanitize (input (sx, y, 1)),
            _sanitize (input (sx, y, 2)) };
    const RGB base = _compress_into_gamut (dt::transform (to_base, rgb));
    RGB rendering = dt::transform (to_rendering, base);
    // matrix roundoff on a negative gray can survive gamut compression
    // as a positive color and is then amplified by the log curve
    const Expr neutral
        = neutral_axis != 0 && rgb[0] == rgb[1] && rgb[0] == rgb[2];
    for (auto &value : rendering)
      value = select (neutral, max (rgb[0], 0.f), value);
    const RGB result = dt::transform (to_pipe, tone_map (rendering));
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (sx, y, 3) });
    if (get_target ().has_gpu_feature ())
      dt::schedule_rgba (get_target (), input, output, x, y, c);
    else
      {
        // keep the same vector math for narrow windows and whole rows
        dt::interleaved_rgba (input);
        dt::interleaved_rgba (output);
        output.bound (c, 0, 4)
            .reorder (c, x, y)
            .unroll (c)
            .vectorize (x, get_target ().natural_vector_size<float> (),
                        TailStrategy::PredicateStores)
            .parallel (y);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (AgX, dt_agx)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
