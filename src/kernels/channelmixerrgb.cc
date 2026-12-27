/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "pointwise.h"

#include <limits>

namespace
{
using namespace Halide;
using dt::RGB;

constexpr float norm_min = 0x1p-16f;
constexpr float inverse_sqrt_3 = 0.5773502691896258f;

template <typename Weights>
static Expr
_dot (const RGB &v, const Weights &weights)
{
  return v[0] * weights[0] + v[1] * weights[1] + v[2] * weights[2];
}

static Expr
_norm (const RGB &v)
{
  return max (sqrt (_dot (v, v)), norm_min);
}

static RGB
_clip (RGB v, Expr enabled)
{
  for (auto &component : v)
    component = select (enabled, max (component, 0.f), component);
  return v;
}

static RGB
_gamut_mapping (const RGB &xyz, Expr compression, Expr clip)
{
  const Expr Y = xyz[1];
  const Expr sum = xyz[0] + Y + xyz[2];
  const Expr x = select (sum > 0.f, xyz[0] / sum, 0.34567f);
  const Expr y = select (sum > 0.f, Y / sum, 0.35850f);
  const Expr den = -2.f * x + 12.f * y + 3.f;
  Expr u = select (den == 0.f, 0.f, 4.f * x / den),
       v = select (den == 0.f, 0.f, 9.f * y / den);

  // move the chromaticity towards D50 without crossing it
  constexpr float white_u = 0.20915914598542354f, white_v = 0.488075320769787f;
  const Expr du = white_u - u, dv = white_v - v;
  const Expr delta = Y * (du * du + dv * dv);
  const Expr correction
      = select (compression == 0.f, 0.f, compression == 1.f, delta,
                pow (clamp (delta, 0.f, 1.f), compression));
  const Expr new_u = fma (correction, du, u), new_v = fma (correction, dv, v);
  u = select (u > white_u, max (new_u, white_u), min (new_u, white_u));
  v = select (v > white_v, max (new_v, white_v), min (new_v, white_v));

  const Expr divisor = 6.f * u - 16.f * v + 12.f;
  Expr mapped_x = 9.f * u / divisor,
       mapped_y = max (4.f * v / divisor, norm_min);
  mapped_x = select (clip, max (mapped_x, 0.f), mapped_x);
  const Expr scale = mapped_x + mapped_y;
  mapped_x = select (scale >= 1.f, mapped_x / scale, mapped_x);
  mapped_y = select (scale >= 1.f, mapped_y / scale, mapped_y);
  return { Y * mapped_x / mapped_y, Y,
           Y * (1.f - mapped_x - mapped_y) / mapped_y };
}

class CheckerPatches : public Generator<CheckerPatches>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> boxes{ "boxes" };
  Input<float[9]> inverse{ "inverse" };
  Input<float> radius_x{ "radius_x" }, radius_y{ "radius_y" };
  Output<Buffer<float, 2>> output{ "output" };

  void
  generate ()
  {
    dt::interleaved_rgba (input);
    boxes.dim (0).set_min (0);
    output.dim (0).set_bounds (0, 4);
    output.dim (1).set_min (0);

    Var c, k, y;
    RDom r (0, input.dim (0).extent (), 0, input.dim (1).extent ());
    r.where (r.x >= cast<int> (boxes (6 * k))
             && r.x < cast<int> (boxes (6 * k + 1))
             && r.y >= cast<int> (boxes (6 * k + 2))
             && r.y < cast<int> (boxes (6 * k + 3)));

    // the homography maps local pixel centers into the unwarped chart
    const Expr x0 = r.x + .5f, y0 = r.y + .5f;
    const auto project = [&] (int i)
      {
        return x0 * inverse[3 * i] + y0 * inverse[3 * i + 1]
               + inverse[3 * i + 2];
      };
    const Expr u
        = strict_float (project (0) / project (2) - boxes (6 * k + 4));
    const Expr v
        = strict_float (project (1) / project (2) - boxes (6 * k + 5));
    r.where (abs (u) < radius_x && abs (v) < radius_y);

    output (c, k) = 0.f;
    output (c, k) += select (
        c == 3, 1.f,
        input (input.dim (0).min () + r.x, input.dim (1).min () + r.y, c));
    Func rows = output.update ().rfactor (r.y, y);
    rows.compute_root ().bound (c, 0, 4).reorder (c, y, k).unroll (c);
    rows.update ().reorder (c, r.x, y, k).unroll (c);
    output.bound (c, 0, 4).unroll (c);
    output.update ().reorder (c, r.y, k).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var yi, ki;
        rows.gpu_tile (y, k, yi, ki, 64, 1, TailStrategy::GuardWithIf);
        rows.update ().gpu_tile (y, k, yi, ki, 64, 1,
                                 TailStrategy::GuardWithIf);
        output.gpu_tile (k, ki, 32, TailStrategy::GuardWithIf);
        output.update ().gpu_tile (k, ki, 32, TailStrategy::GuardWithIf);
      }
    else
      {
        rows.parallel (k);
        rows.update ().parallel (k);
      }
  }
};

class ColorCalibration : public Generator<ColorCalibration>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> from_rgb{ "from_rgb" }, mix_to_xyz{ "mix_to_xyz" };
  Input<float[9]> from_xyz{ "from_xyz" }, to_xyz{ "to_xyz" },
      to_rgb{ "to_rgb" };
  Input<float[3]> white{ "white" }, illuminant{ "illuminant" };
  Input<float[3]> saturation{ "saturation" }, lightness{ "lightness" },
      gray{ "gray" };
  Input<float> power{ "power" }, gamut{ "gamut" };
  Input<int> bradford{ "bradford" }, nonlinear{ "nonlinear" },
      version{ "version" };
  Input<int> clip{ "clip" }, monochrome{ "monochrome" };
  Output<Buffer<float, 3>> output{ "output" };

  RGB
  adapt (const RGB &rgb)
  {
    // nonlinear Bradford needs Y before the cone transform
    const RGB base = dt::transform (from_rgb, rgb);
    const RGB lms = dt::transform (from_xyz, base);
    const Expr scale
        = select (base[1] > norm_min, base[1] + norm_min, norm_min);
    RGB result;
    for (int c = 0; c < 3; c++)
      {
        const Expr ratio = (lms[c] / scale) / illuminant[c];
        const Expr adjusted
            = c == 2 ? select (ratio > 0.f, pow (ratio, power), ratio) : ratio;
        result[c]
            = select (nonlinear != 0, white[c] * adjusted * scale,
                      bradford != 0, white[c] * (base[c] / illuminant[c]),
                      base[c] * white[c] / illuminant[c]);
      }
    return result;
  }

  RGB
  luma_chroma (const RGB &v)
  {
    const Expr avg = max ((v[0] + v[1] + v[2]) * (1.f / 3.f), norm_min);
    const Expr length = _norm (v);
    Expr norm = select (version == 2, length * inverse_sqrt_3, length);
    RGB ratios;
    Expr coeff = 0.f;
    for (int c = 0; c < 3; c++)
      {
        ratios[c] = v[c] / norm;
        const Expr d = 1.f - ratios[c];
        coeff += d * d * saturation[c];
      }
    coeff = select (version == 0, coeff,
                    _dot (ratios, saturation) * (1.f / 3.f));
    for (auto &r : ratios)
      r = max (select (coeff == 1.f, 1.f, fma (1.f - r, coeff, r)),
               min (r, 0.f));

    norm = select (version == 2, norm / (_norm (ratios) * inverse_sqrt_3),
                   norm);
    norm *= max (1.f + _dot (v, lightness) / avg, 0.f);
    for (auto &r : ratios)
      r *= norm;
    return ratios;
  }

  void
  generate ()
  {
    Var x, y, c;
    const Expr clipping = clip != 0;
    const Expr low
        = select (clipping, 0.f, -std::numeric_limits<float>::max ());
    RGB rgb;
    for (int i = 0; i < 3; i++)
      rgb[i] = max (input (x, y, i), low);
    Func mix, mapped, toned;
    const auto stage = [&] (Func &f, const RGB &v)
      {
        f (x, y) = Tuple (strict_float (v[0]), strict_float (v[1]),
                          strict_float (v[2]));
        return RGB{ f (x, y)[0], f (x, y)[1], f (x, y)[2] };
      };
    const RGB mixed = stage (
        mix, _clip (dt::transform (mix_to_xyz, adapt (rgb)), clipping));
    const RGB xyz = stage (mapped, _gamut_mapping (mixed, gamut, clipping));
    const RGB adjusted = stage (
        toned,
        _clip (luma_chroma (_clip (dt::transform (from_xyz, xyz), clipping)),
               clipping));
    const Expr level = max (_dot (adjusted, gray), 0.f);
    RGB result = _clip (
        dt::transform (to_rgb,
                       _clip (dt::transform (to_xyz, adjusted), clipping)),
        clipping);
    for (auto &r : result)
      r = select (monochrome != 0, level, r);
    output (x, y, c) = strict_float (
        mux (c, { result[0], result[1], result[2], input (x, y, 3) }));
    dt::interleaved_rgba (input);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    Var xi, yi;
    if (get_target ().has_gpu_feature ())
      {
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        for (auto f : { mix, mapped, toned })
          f.compute_at (output, xi);
      }
    else
      {
        output.parallel (y);
        for (auto f : { mix, mapped, toned })
          f.compute_at (output, x);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (ColorCalibration, dt_channelmixerrgb)
HALIDE_REGISTER_GENERATOR (CheckerPatches, dt_checker_patches)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
