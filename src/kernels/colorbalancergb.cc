/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gamut.h"
#include "jzazbz.h"
#include "pointwise.h"
#include "ucs.h"
#include "yrg.h"

namespace
{
using namespace Halide;
using dt::RGB;

constexpr float to_xyz[]
    = { 1.80794659f, .61783960f, -.12546960f, -1.29971660f, .39595453f,
        .20478038f,  .34785879f, -.04104687f, 1.74274183f };

constexpr float pi = 3.141592653589793f;
constexpr float red = .21902143f, green = .54371398f;

Expr
_bin (Expr u, Expr v)
{
  return clamp (cast<int> (round ((atan2 (v, u) + pi) * (511.f / (2.f * pi)))),
                0, 511);
}

class JzGamut : public Generator<JzGamut>
{
public:
  Input<float[9]> matrix{ "matrix" };
  Output<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    Var i;
    Func saturation;
    saturation (i) = 0.f;
    RDom rgb (0, 92, 0, 92, 0, 92);
    const RGB xyz
        = dt::transform (matrix, { rgb.x / 91.f, rgb.y / 91.f, rgb.z / 91.f });
    const auto [j, a, b] = dt::xyz_to_jzazbz (xyz);
    const Expr bin = _bin (a, b);
    saturation (bin) = max (saturation (bin),
                            select (j > 0.f, sqrt (a * a + b * b) / j, 0.f));
    Expr sum = 0.f;
    for (int offset = -2; offset <= 2; ++offset)
      sum += saturation ((i + offset) % 512);
    output (i) = sum / 5.f;
    output.dim (0).set_bounds (0, 512);
    saturation.compute_root ();
  }
};

class UcsGamut : public Generator<UcsGamut>
{
public:
  Input<float[9]> matrix{ "matrix" };
  Output<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    Var i;
    Func bins;
    bins (i) = Tuple (0.f, 0);
    RDom sample (0, 50 * 512);
    const Expr angle = sample * (2.f * pi / (50 * 512)) - pi;
    const Expr dx = cos (angle), dy = sin (angle);
    constexpr float x0 = .31271f, y0 = .32902f;
    std::array<Expr, 3> x, y;
    for (int k = 0; k < 3; ++k)
      {
        const Expr X = max (matrix[3 * k], 0.f),
                   Y = max (matrix[3 * k + 1], 0.f),
                   Z = max (matrix[3 * k + 2], 0.f);
        x[k] = X / (X + Y + Z) - x0;
        y[k] = Y / (X + Y + Z) - y0;
      }
    // D65 is inside the triangle. the first supporting line on each ray
    // gives the boundary, including at vertical rays
    Expr radius = 1.f;
    for (int k = 0; k < 3; ++k)
      {
        const int n = (k + 1) % 3;
        const Expr denom = dx * (y[n] - y[k]) - dy * (x[n] - x[k]);
        const Expr t = (x[k] * y[n] - y[k] * x[n]) / denom;
        radius = select (denom > 0.f, min (radius, t), radius);
      }
    const Expr xp = x0 + dx * radius, yp = y0 + dy * radius;
    const RGB luv = dt::xyz_to_ucs_luv ({ xp, yp, 1.f - xp - yp });
    const Expr u = luv[1], v = luv[2], bin = _bin (u, v);
    bins (bin) = Tuple (bins (bin)[0] + u * u + v * v, bins (bin)[1] + 1);
    output (i) = bins (i)[0] / max (bins (i)[1], 1);
    output.dim (0).set_bounds (0, 512);
    bins.compute_root ();
  }
};

RGB
_opacity (Expr x, Expr shadow, Expr highlight, Expr gray)
{
  const Expr delta = x - gray;
  const Expr alpha = 1.f / (1.f + exp (delta / gray * shadow));
  const Expr beta = 1.f / (1.f + exp (-delta / gray * highlight));
  const Expr middle = (1.f - alpha) * (1.f - beta);
  const Expr weight = shadow * shadow * highlight * highlight
                      / (shadow * shadow + highlight * highlight);
  return { alpha, 8.f * exp (-.25f * delta * delta * weight) * middle * middle,
           beta };
}

class BalanceParams : public Generator<BalanceParams>
{
public:
  Input<float[4]> luminance{ "luminance" }, chroma{ "chroma" }, hue{ "hue" };
  Output<Buffer<float, 2>> output{ "output" };
  void
  generate ()
  {
    Var i, c;
    const auto grading = [] (Expr radius, Expr degrees)
      {
        const Expr angle = (degrees - 30.f) * (pi / 180.f);
        return dt::transform (
            dt::to_grading, dt::yrg_to_lms ({ 1.f, red + radius * cos (angle),
                                              green + radius * sin (angle) }));
      };
    const RGB norm = grading (0.f, 0.f);
    for (int k = 0; k < 4; ++k)
      {
        RGB value = grading (chroma[k], hue[k]);
        for (int j = 0; j < 3; ++j)
          {
            const Expr delta = value[j] - norm[j];
            value[j] = k == 0   ? delta + norm[j] * luminance[k]
                       : k == 2 ? 1.f / (1.f + delta)
                                : 1.f + delta + luminance[k];
          }
        if (k == 0)
          output (c, i) = mux (c, { value[0], value[1], value[2] });
        else
          output (c, k) = mux (c, { value[0], value[1], value[2] });
      }
    output.dim (0).set_bounds (0, 3);
    output.dim (1).set_bounds (0, 4);
  }
};

class MaskCurves : public Generator<MaskCurves>
{
public:
  Input<float> shadow{ "shadow" }, highlight{ "highlight" }, gray{ "gray" };
  Output<Buffer<float, 2>> output{ "output" };
  void
  generate ()
  {
    Var i, c;
    const auto [a, b, d] = _opacity (i / 511.f, shadow, highlight, gray);
    output (i, c) = mux (c, { a, b, d });
    output.dim (0).set_bounds (0, 512);
    output.dim (1).set_bounds (0, 3);
    output.bound (c, 0, 3).unroll (c);
  }
};

class BalancePick : public Generator<BalancePick>
{
public:
  Input<float[9]> from_pipe{ "from_pipe" };
  Input<float[3]> rgb{ "rgb" };
  Output<Buffer<float, 1>> output{ "output" };
  void
  generate ()
  {
    Var c;
    const auto [Y, r, g] = dt::lms_to_yrg (
        dt::transform (from_pipe, { rgb[0], rgb[1], rgb[2] }));
    const Expr a = r - red, b = g - green;
    output (c) = mux (c, { Y, sqrt (a * a + b * b) * Y,
                           atan2 (b, a) * (180.f / pi) + 30.f });
    output.dim (0).set_bounds (0, 3);
  }
};

class BalanceGradient : public Generator<BalanceGradient>
{
public:
  Input<float[9]> to_display{ "to_display" };
  Input<float> hue{ "hue" };
  Output<Buffer<float, 2>> output{ "output" };
  void
  generate ()
  {
    Var i, c;
    const Expr stop = i / cast<float> (output.dim (0).extent () - 1);
    const Expr angle
        = (select (hue < 0.f, 360.f * stop, hue) - 30.f) * (pi / 180.f);
    const Expr dr = cos (angle), dg = sin (angle);
    const RGB neutral = dt::transform (
        to_display,
        dt::transform (dt::to_lms, { red, green, 1.f - red - green }));
    const RGB delta = dt::transform (
        to_display, dt::transform (dt::to_lms, { dr, dg, -dr - dg }));
    Expr chroma = select (hue < 0.f, .2f, stop);
    for (int k = 0; k < 3; ++k)
      chroma = select (delta[k] < 0.f, min (chroma, -neutral[k] / delta[k]),
                       chroma);
    RGB rgb;
    for (int k = 0; k < 3; ++k)
      rgb[k] = neutral[k] + chroma * delta[k];
    const Expr peak = max (rgb[0], rgb[1], rgb[2]);
    output (i, c) = max (mux (c, { rgb[0], rgb[1], rgb[2] }) / peak, 0.f);
    output.dim (1).set_bounds (0, 3);
  }
};

template <typename Weights>
static Expr
_dot (const RGB &v, const Weights &weights)
{
  return v[0] * weights[0] + v[1] * weights[1] + v[2] * weights[2];
}

template <bool Jz>
class ColorBalanceRGB : public Generator<ColorBalanceRGB<Jz>>
{
public:
  template <typename T> using Input = GeneratorInput<T>;

  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> gamut{ "gamut" };
  Input<float[9]> from_pipe{ "from_pipe" }, to_pipe{ "to_pipe" };
  Input<float[3]> offset{ "offset" }, shadows{ "shadows" },
      midtones{ "midtones" }, highlights{ "highlights" };
  Input<float> midtones_y{ "midtones_y" };
  Input<float> shadows_weight{ "shadows_weight" };
  Input<float> highlights_weight{ "highlights_weight" },
      mask_gray{ "mask_gray" };
  Input<float> white{ "white" }, gray{ "gray" }, contrast{ "contrast" },
      lightness{ "lightness" };
  Input<float> cosine{ "cosine" }, sine{ "sine" }, vibrance{ "vibrance" };
  Input<float> global_chroma{ "global_chroma" }, global_sat{ "global_sat" },
      global_brilliance{ "global_brilliance" };
  Input<float[3]> chroma{ "chroma" }, saturation{ "saturation" },
      brilliance{ "brilliance" };
  Input<float> size{ "size" };
  Input<int> display{ "display" }, origin_x{ "origin_x" },
      origin_y{ "origin_y" };
  Input<float[3]> checker_1{ "checker_1" }, checker_2{ "checker_2" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  RGB
  grading_rgb (const RGB &yrg, const RGB &mask)
  {
    const Expr r = yrg[1] - red, g = yrg[2] - green;
    const Expr c = sqrt (r * r + g * g);
    const Expr boost = global_chroma + _dot (mask, chroma)
                       + vibrance * (1.f - pow (c, abs (vibrance)));

    // rotate and scale the vector from the white point, then bound its length
    // by the three sides of the Filmlight chromaticity triangle
    const Expr dr = cosine * r - sine * g, dg = sine * r + cosine * g;
    constexpr float blue = 1.f - red - green;
    const Expr scale = max (1.f + boost, 0.f);
    const Expr R = 1.f + scale * dr / red;
    const Expr G = 1.f + scale * dg / green;
    const Expr B = 1.f - scale * (dr + dg) / blue;
    // subtracting the minimum in white-relative coordinates puts the
    // clipped channel exactly at zero before a possibly negative power
    const Expr edge = min (0.f, R, G, B);
    const RGB rgb{ red * (R - edge), green * (G - edge), blue * (B - edge) };
    const Expr Y = dt::lms_luminance (dt::transform (dt::to_lms, rgb));
    const Expr gain = yrg[0] / Y;
    return { rgb[0] * gain, rgb[1] * gain, rgb[2] * gain };
  }

  // at the power and contrast limits the slope can become infinite.
  // bound each power in log space before multiplying by its pivot
  Expr
  power (Expr value, Expr exponent)
  {
    return select (exponent == 0.f, 1.f, value == 0.f && exponent > 0.f, 0.f,
                   exp (min (exponent * log (max (value, FLT_MIN)), 45.f)));
  }

  RGB
  grade (const RGB &yrg, const RGB &mask)
  {
    RGB rgb = grading_rgb (yrg, mask);
    for (int i = 0; i < 3; i++)
      {
        const Expr slope
            = (1.f - mask[2]) * (1.f - mask[0] + mask[0] * shadows[i])
              + mask[2] * highlights[i];
        const Expr v = (rgb[i] + offset[i]) * slope;
        rgb[i] = power (abs (v) / white, midtones[i])
                 * select (v < 0.f, -white, white);
      }
    RGB adjusted = dt::lms_to_yrg (dt::transform (dt::to_lms, rgb));
    const Expr Y = white * power (max (adjusted[0] / white, 0.f), midtones_y);
    adjusted[0] = gray * power (Y / gray, contrast);
    return dt::transform (to_xyz, dt::yrg_to_lms (adjusted));
  }

  RGB
  jz_adjust (const RGB &xyz, Expr saturation_boost, Expr brilliance_boost)
  {
    const RGB jab = dt::xyz_to_jzazbz (xyz);
    const Expr h = atan2 (jab[2], jab[1]);
    const Expr c = sqrt (jab[1] * jab[1] + jab[2] * jab[2]);
    const Expr t = atan2 (c, jab[0]);
    const Expr cos_t = cos (t), sin_t = sin (t);
    const Expr radius = jab[0] * cos_t + c * sin_t;
    const Expr tangent
        = radius * clamp (t * saturation_boost, -t, 1.5707963267948966f - t);
    const Expr radial = max (radius * (1.f + brilliance_boost), 0.f);
    const Expr J = max (radial * cos_t - tangent * sin_t, 0.f);
    const Expr C = max (radial * sin_t + tangent * cos_t, 0.f);
    const Expr limit = dt::lookup_gamut (gamut, h);
    const Expr sat
        = select (J > 0.f, dt::soft_clip (C / J, .8f * limit, limit), limit);
    const Expr jz = .5f * (J + select (sat > 0.f, C / sat, J));
    const Expr cz
        = dt::clip_jz_chroma (jz, .5f * (C + J * sat), cos (h), sin (h));
    return dt::jzazbz_to_xyz ({ jz, cz * cos (h), cz * sin (h) });
  }

  RGB
  ucs_adjust (const RGB &xyz, Expr saturation_boost, Expr brilliance_boost)
  {
    const RGB jch = dt::xyz_to_ucs (xyz, lightness);
    const Expr c = jch[1], b = dt::ucs_brightness (jch[0], c);
    const Expr radius = sqrt (c * c + b * b);
    const Expr sin_t = select (radius > 0.f, c / radius, 0.f);
    const Expr cos_t = select (radius > 0.f, b / radius, 0.f);
    const Expr P = max (c, FLT_MIN);
    const Expr W = sin_t * c + cos_t * b;
    const Expr limit = sqrt (P * P + W * W) / P;
    const Expr a = dt::soft_clip (max (1.f + saturation_boost, 0.f),
                                  .5f * limit, limit);
    const Expr tangent = (a - 1.f) * P;
    const Expr radial = sqrt (max (P * P * (1.f - a * a) + W * W, 0.f))
                        * max (1.f + brilliance_boost, 0.f);
    const Expr C = max (cos_t * tangent + sin_t * radial, 0.f);
    const Expr B = max (cos_t * radial - sin_t * tangent, 0.f);
    const Expr J = dt::ucs_lightness (B, C);
    const Expr boundary = dt::ucs_chroma (
        J * lightness, dt::lookup_gamut (gamut, jch[2]), lightness);
    const Expr max_sat
        = dt::ucs_saturation (boundary, dt::ucs_brightness (J, boundary));
    const Expr sat = dt::ucs_saturation (C, B);
    const Expr chroma_out = B * dt::soft_clip (sat, .8f * max_sat, max_sat);
    RGB result = dt::ucs_to_xyz (
        { dt::ucs_lightness (B, chroma_out), chroma_out, jch[2] }, lightness);
    // near the lightness asymptote a round trip loses several percent of Y
    const Expr unchanged = a == 1.f && brilliance_boost == 0.f
                           && sat <= .8f * max_sat && xyz[1] > 0.f;
    const Expr upper = dt::ucs_luminance (dt::ucs_max_lightness);
    const Expr scale = min (1.f, upper / xyz[1]);
    for (int i = 0; i < 3; ++i)
      result[i] = select (unchanged, max (xyz[i], 0.f) * scale, result[i]);
    return result;
  }

  void
  generate ()
  {
    Var x, y, c;
    const Expr source = min (x, input.dim (0).max ());
    RGB rgb;
    for (int i = 0; i < 3; i++)
      rgb[i] = max (input (source, y, i), 0.f);
    RGB yrg = dt::lms_to_yrg (dt::transform (from_pipe, rgb));
    yrg[0] = max (yrg[0], 0.f);
    const RGB mask = _opacity (pow (yrg[0], .4101205819200422f),
                               shadows_weight, highlights_weight, mask_gray);
    const RGB graded = grade (yrg, mask);
    const Expr sat = global_sat + _dot (mask, saturation);
    const Expr bri = global_brilliance + _dot (mask, brilliance);
    Func stage;
    stage (x, y) = Tuple (graded[0], graded[1], graded[2], sat, bri);
    const RGB xyz{ stage (x, y)[0], stage (x, y)[1], stage (x, y)[2] };
    const RGB adjusted
        = Jz ? jz_adjust (xyz, stage (x, y)[3], stage (x, y)[4])
             : ucs_adjust (xyz, stage (x, y)[3], stage (x, y)[4]);
    RGB out = dt::transform (to_pipe, adjusted);
    const Expr column = cast<int> (floor ((x - origin_x + .5f) / size));
    const Expr row = cast<int> (floor ((y - origin_y + .5f) / size));
    const Expr even = ((column + row) & 1) == 0;
    const Expr amount
        = select (display == 1, mask[0], display == 2, mask[1], mask[2]);
    for (int i = 0; i < 3; i++)
      {
        const Expr color = select (even, checker_2[i], checker_1[i]);
        const Expr value = max (out[i], 0.f);
        out[i] = select (display != 0, lerp (color, value, amount), value);
      }
    output (x, y, c)
        = mux (c, { out[0], out[1], out[2], input (source, y, 3) });
    gamut.dim (0).set_bounds (0, 512);
    dt::interleaved_rgba (input);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    const auto target = this->get_target ();
    Var xi, yi;
    if (target.has_gpu_feature ())
      {
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        stage.compute_at (output, xi);
      }
    else
      {
        // use full lanes even at a partial tile edge, where scalar
        // transcendental functions would round differently
        const int lanes = target.template natural_vector_size<float> ();
        output.split (x, x, xi, lanes, TailStrategy::PredicateStores)
            .vectorize (xi)
            .parallel (y);
        stage.compute_at (output, x).vectorize (x, lanes,
                                                TailStrategy::RoundUp);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (JzGamut, dt_jz_gamut)
HALIDE_REGISTER_GENERATOR (UcsGamut, dt_ucs_gamut)
HALIDE_REGISTER_GENERATOR (BalanceParams, dt_colorbalancergb_params)
HALIDE_REGISTER_GENERATOR (MaskCurves, dt_colorbalancergb_curves)
HALIDE_REGISTER_GENERATOR (BalancePick, dt_colorbalancergb_pick)
HALIDE_REGISTER_GENERATOR (BalanceGradient, dt_colorbalancergb_gradient)
HALIDE_REGISTER_GENERATOR (ColorBalanceRGB<true>, dt_colorbalancergb_jz)
HALIDE_REGISTER_GENERATOR (ColorBalanceRGB<false>, dt_colorbalancergb_ucs)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
