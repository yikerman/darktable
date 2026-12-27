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

constexpr float from_prophoto[]
    = { .7976749f, .2880402f, 0.f,       .1351917f, .7118741f,
        0.f,       .0313534f, .0000857f, .8252100f };
constexpr float to_prophoto[]
    = { 1.3459433f, -.5445989f, 0.f,       -.2556075f, 1.5081673f,
        0.f,        -.0511118f, .0205351f, 1.2118128f };
constexpr float from_rec709[]
    = { .4360747f, .2225045f, .0139322f, .3850649f, .7168786f,
        .0971045f, .1430804f, .0606169f, .7141733f };
constexpr float to_rec709[]
    = { 3.1338561f, -.9787684f, .0719453f, -1.6168667f, 1.9161415f,
        -.2289914f, -.4906146f, .0334540f, 1.4052427f };

// saturation at most doubles the linear magnitude. after the RGB matrix
// and white normalization it is below 4 * max_linear. the negative Lab
// branch multiplies by kappa (< 1024), divides by 116 and then takes
// differences scaled by at most 500
constexpr float max_linear = 0x1p108f;
// the nonlinear sRGB decode raises 2^45 to 2.4, giving 2^108
constexpr float max_encoded = 1.055f * 0x1p45f - .055f;

Expr
_grade_power (const Expr &base, const Expr &power, const Expr &limit)
{
  const Expr unit = base == 1.f;
  const Expr zero = base == 0.f;
  const Expr exponent = power * log (select (zero, 1.f, base));
  const Expr upper = log (limit);
  const Expr low = log (Expr (0x1p-126f));
  return select (power == 0.f || unit, 1.f, zero,
                 select (power < 0.f, limit, 0.f), exponent >= upper, limit,
                 exponent < low, 0.f, exp (clamp (exponent, low, upper)));
}

Expr
_saturate (Expr value, Expr luma, Expr amount)
{
  return select (abs (amount - 1.f) > 1e-6f, luma + amount * (value - luma),
                 value);
}

template <class Values>
dt::RGB
_neutralize (const Values &p, const Expr &srgb)
{
  const dt::RGB rgb{ p[1], p[2], p[3] };
  const Expr luma = dt::transform (from_prophoto, rgb)[1];
  return { select (srgb, rgb[0], rgb[0] - luma + 1.f),
           select (srgb, rgb[1], rgb[1] - luma + 1.f),
           select (srgb, rgb[2], rgb[2] - luma + 1.f) };
}

class ColorBalance : public Generator<ColorBalance>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> mode{ "mode" };
  Input<float[4]> lift{ "lift" }, gamma{ "gamma" }, gain{ "gain" };
  Input<float> saturation{ "saturation" }, saturation_out{ "saturation_out" };
  Input<float> contrast{ "contrast" }, grey{ "grey" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr lgg = mode == 0, sop = mode == 1, srgb = mode == 2;
    const dt::RGB lift_rgb = _neutralize (lift, srgb);
    const dt::RGB gamma_rgb = _neutralize (gamma, srgb);
    const dt::RGB gain_rgb = _neutralize (gain, srgb);
    const dt::RGB xyz = dt::lab_to_xyz (
        { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    const auto photo = dt::transform (to_prophoto, xyz);
    const auto display = dt::transform (to_rec709, xyz);
    dt::RGB rgb;
    for (int k = 0; k < 3; ++k)
      {
        const Expr v = _saturate (photo[k], xyz[1], saturation);
        const Expr encoded = select (srgb, dt::encode_srgb (display[k]), lgg,
                                     pow (max (v, 0.f), 1.f / 2.2f), v);
        const Expr g = gain_rgb[k] * gain[0];
        const Expr l = 2.f - lift_rgb[k] * lift[0];
        const Expr slope = select (sop, g, l * g);
        const Expr offset
            = select (sop, lift_rgb[k] + lift[0] - 2.f, (1.f - l) * g);
        const Expr gamma_product = gamma_rgb[k] * gamma[0];
        const Expr inverse_gamma
            = select (gamma_product != 0.f, 1.f / gamma_product, 1e6f);
        const Expr power
            = select (sop, (2.f - gamma_rgb[k]) * (2.f - gamma[0]), lgg,
                      2.2f * inverse_gamma, inverse_gamma);
        const Expr base = max (encoded * slope + offset, 0.f);
        const Expr adjusted = _grade_power (
            base, power, select (srgb, max_encoded, max_linear));
        rgb[k] = select (srgb, dt::decode_srgb (adjusted), adjusted);
      }

    // keep each triplet live for one pixel so Halide does not inline the
    // guarded powers into each component of the next color transform
    Func grade ("grade");
    grade (x, y) = Tuple (rgb[0], rgb[1], rgb[2]);
    for (int k = 0; k < 3; ++k)
      rgb[k] = grade (x, y)[k];

    const Expr luma = dt::transform (from_prophoto, rgb)[1];
    const Expr pivot = grey / 100.f, power = 1.f / contrast;
    const Expr use_contrast
        = abs (select (sop, contrast, power) - 1.f) > 1e-6f;
    for (auto &v : rgb)
      {
        const Expr sat = _saturate (v, luma, saturation_out);
        v = select (srgb, v, use_contrast,
                    pivot
                        * _grade_power (max (sat, 0.f) / pivot, power,
                                        max_linear / pivot),
                    sat);
      }
    Func graded ("graded");
    graded (x, y) = Tuple (rgb[0], rgb[1], rgb[2]);
    for (int k = 0; k < 3; ++k)
      rgb[k] = graded (x, y)[k];

    const auto photo_xyz = dt::transform (from_prophoto, rgb);
    const auto display_xyz = dt::transform (from_rec709, rgb);
    const auto lab
        = dt::xyz_to_lab ({ select (srgb, display_xyz[0], photo_xyz[0]),
                            select (srgb, display_xyz[1], photo_xyz[1]),
                            select (srgb, display_xyz[2], photo_xyz[2]) });
    output (x, y, c)
        = strict_float (mux (c, { lab[0], lab[1], lab[2], input (x, y, 3) }));
    dt::interleaved_rgba (input);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        grade.compute_at (output, xi);
        graded.compute_at (output, xi);
      }
    else
      {
        output.parallel (y);
        grade.compute_at (output, x);
        graded.compute_at (output, x);
      }
  }
};

class ColorBalanceSample : public Generator<ColorBalanceSample>
{
public:
  Input<float> l{ "l" }, a{ "a" }, b{ "b" };
  Output<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    Var c;
    const auto xyz = dt::lab_to_xyz ({ l, a, b });
    const auto rgb = dt::transform (to_prophoto, xyz);
    output (c) = mux (c, { rgb[0], rgb[1], rgb[2], xyz[1] });
    output.dim (0).set_bounds (0, 4);
  }
};
}

HALIDE_REGISTER_GENERATOR (ColorBalance, dt_colorbalance)
HALIDE_REGISTER_GENERATOR (ColorBalanceSample, dt_colorbalance_sample)
