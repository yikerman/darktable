/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gamut.h"
#include "gaussian.h"
#include "pointwise.h"
#include "ucs.h"

#include <variant>

namespace
{
using namespace Halide;

constexpr float pi = 3.141592653589793f;

template <typename Image, typename Matrix>
static dt::RGB
_jch (const Image &input, const Matrix &to_xyz, Expr white, Expr x, Expr y)
{
  dt::RGB rgb;
  for (int i = 0; i < 3; i++)
    rgb[i] = max (input (x, y, i), 0.f);
  return dt::xyz_to_ucs (dt::transform (to_xyz, rgb), white);
}

class HarmonyHistogram : public Generator<HarmonyHistogram>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> to_xyz{ "to_xyz" };
  Input<float> white{ "white" };
  Output<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    dt::interleaved_rgba (input);
    output.dim (0).set_min (0);
    const Expr n = output.dim (0).extent ();
    Var i, x;
    RDom r (input.dim (0).min (), input.dim (0).extent (),
            input.dim (1).min (), input.dim (1).extent ());
    const dt::RGB jch = _jch (input, to_xyz, white, r.x, r.y);
    const Expr hue = (jch[2] + pi) / (2.f * pi);
    output (i) = 0.f;
    output (cast<int> (hue * n) % n) += select (jch[1] > .01f, jch[1], 0.f);

    // independent columns keep floating-point sums ordered without device
    // atomics
    Func columns = output.update ().rfactor (r.x, x);
    columns.compute_root ();
    columns.update ().reorder (r.y, x);
    output.update ().reorder (r.x, i);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, ii;
        columns.gpu_tile (i, x, ii, xi, 16, 16, TailStrategy::GuardWithIf);
        columns.update ().gpu_tile (x, xi, 64, TailStrategy::GuardWithIf);
        output.gpu_tile (i, ii, 128, TailStrategy::GuardWithIf);
        output.update ().gpu_tile (i, ii, 128, TailStrategy::GuardWithIf);
      }
    else
      {
        columns.parallel (x);
        columns.update ().parallel (x);
      }
  }
};

template <bool Smooth>
class ColorHarmonizer : public Generator<ColorHarmonizer<Smooth>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> gamut{ "gamut" };
  GeneratorInput<float[9]> to_xyz{ "to_xyz" }, from_xyz{ "from_xyz" };
  GeneratorInput<float[4]> nodes{ "nodes" }, saturation{ "saturation" };
  GeneratorInput<int> count{ "count" };
  GeneratorInput<float> falloff{ "falloff" }, strength{ "strength" },
      cutoff{ "cutoff" };
  GeneratorInput<float> white{ "white" };
  std::conditional_t<Smooth, dt::Gaussian, std::monostate> gaussian;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  Func
  corrections (Var x, Var y, Var c, Expr hue)
  {
    // consider both paths around the circle to avoid a discontinuity opposite
    // a lone node
    Expr diff[4], nearest = 1.f;
    for (int i = 0; i < 4; i++)
      {
        const Expr d = nodes[i] - hue;
        diff[i] = d - floor (d + .5f);
        nearest = min (nearest, select (i < count, abs (diff[i]), 1.f));
      }
    Expr total = 0.f, shift = 0.f, sat = 0.f;
    for (int i = 0; i < 4; i++)
      {
        const Expr other = diff[i] - select (diff[i] < 0.f, -1.f, 1.f);
        for (const Expr &d : { diff[i], other })
          {
            // blend candidates within one percent of a turn of the nearest
            // distance
            const Expr a = select (
                i < count, max (1.f - (abs (d) - nearest) / .01f, 0.f), 0.f);
            const Expr w = a * exp (-d * d * falloff);
            total += a;
            shift += w * d;
            sat += w * (saturation[i] - 1.f);
          }
      }
    Func map;
    map (x, y, c) = select (c == 0, shift, sat) / total;
    if constexpr (Smooth)
      {
        const Target device_target = this->get_target ();
        map.compute_root ().bound (c, 0, 2).reorder (c, x, y).unroll (c);
        if (device_target.has_gpu_feature ())
          {
            Var xi, yi;
            map.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
          }
        else
          map.vectorize (x, device_target.natural_vector_size<float> (),
                         TailStrategy::GuardWithIf)
              .parallel (y);
        return gaussian.blur (device_target, input, map, 2);
      }
    return map;
  }

  void
  generate ()
  {
    Var x, y, c;
    gamut.dim (0).set_min (0);
    const dt::RGB jch = _jch (input, to_xyz, white, x, y);
    const Expr hue = (jch[2] + pi) / (2.f * pi);
    const Func map = corrections (x, y, c, hue);
    const Expr weight = jch[1] / (jch[1] + cutoff + 1e-5f);
    const Expr shifted = hue + map (x, y, 0) * strength * weight;
    const Expr angle = (shifted - floor (shifted)) * (2.f * pi) - pi;
    const Expr chroma = max (jch[1] * (1.f + map (x, y, 1) * weight), 0.f);

    // keep the relative excess for colors already outside the working gamut
    const Expr current = dt::ucs_chroma (
        jch[0] * white, max (dt::lookup_gamut (gamut, jch[2]), FLT_MIN),
        white);
    const Expr shifted_limit = dt::ucs_chroma (
        jch[0] * white, max (dt::lookup_gamut (gamut, angle), FLT_MIN), white);
    const Expr limit
        = shifted_limit * max (1.f, jch[1] / max (current, FLT_MIN));
    const dt::RGB xyz
        = dt::ucs_to_xyz ({ jch[0], min (chroma, limit), angle }, white);
    const dt::RGB result = dt::transform (from_xyz, xyz);
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], input (x, y, 3) });
    if (this->get_target ().has_gpu_feature ())
      dt::schedule_rgba (this->get_target (), input, output, x, y, c);
    else
      {
        // the vector and scalar transcendental paths round differently near
        // the palette boundaries, so a cropped row must use the same path
        dt::interleaved_rgba (input);
        dt::interleaved_rgba (output);
        output.bound (c, 0, 4).reorder (c, x, y).unroll (c).parallel (y);
      }
  }
};
class HarmonyPalette : public Generator<HarmonyPalette>
{
public:
  Input<Buffer<float, 1>> ucs{ "ucs" };
  Output<Buffer<float, 2>> output{ "output" };

  void
  generate ()
  {
    Var i, channel;
    constexpr float white = dt::ucs_range / (1.f + dt::ucs_half);
    constexpr std::array<float, 9> srgb{ 3.2404542f,  -.9692660f, .0556434f,
                                         -1.5371385f, 1.8760108f, -.2040259f,
                                         -.4985314f,  .0415560f,  1.0572252f };
    const Expr angle = ucs (i) * (2.f * pi) - pi;
    const auto linear = [&] (Expr chroma)
      {
        return dt::transform (srgb,
                              dt::ucs_to_xyz ({ .65f, chroma, angle }, white));
      };
    Var step;
    Func search;
    search (i, step) = Tuple (0.f, 2.f);
    RDom r (0, 16);
    const Expr lo = search (i, r)[0], hi = search (i, r)[1];
    const Expr mid = .5f * (lo + hi);
    const auto [red, green, blue] = linear (mid);
    const Expr valid
        = min (red, green, blue) >= 0.f && max (red, green, blue) <= 1.f;
    search (i, r + 1)
        = Tuple (select (valid, mid, lo), select (valid, hi, mid));
    search.compute_root ();
    search.update ().unscheduled ();

    const auto gray = linear (0.f), swatch = linear (.85f * search (i, 16)[0]),
               edge = linear (search (i, 16)[0]);
    const auto transfer = [] (Expr x)
      {
        const Expr safe = clamp (x, 0.f, 1.f);
        return select (safe <= .0031308f, 12.92f * safe,
                       1.055f * pow (safe, 1.f / 2.4f) - .055f);
      };
    const auto [rr, gg, bb] = swatch;
    const Expr high = max (rr, gg, bb), low = min (rr, gg, bb);
    const Expr delta = high - low;
    const Expr hsv = select (high == rr, (gg - bb) / delta, high == gg,
                             2.f + (bb - rr) / delta, 4.f + (rr - gg) / delta);
    const Expr wrapped = hsv - 6.f * floor (hsv / 6.f);
    const Expr sector = clamp (cast<int> (wrapped), 0, 5);
    constexpr float third = 1.f / 3.f, five_sixths = 5.f / 6.f;
    const Expr ryb = lerp (mux (sector, { 0.f, third, .472217f, .611105f,
                                          .715271f, five_sixths }),
                           mux (sector, { third, .472217f, .611105f, .715271f,
                                          five_sixths, 1.f }),
                           wrapped - cast<float> (sector));
    output (i, channel) = mux (
        channel,
        { transfer (gray[0]), transfer (gray[1]), transfer (gray[2]),
          transfer (swatch[0]), transfer (swatch[1]), transfer (swatch[2]),
          transfer (edge[0]), transfer (edge[1]), transfer (edge[2]), ryb });
    ucs.dim (0).set_min (0);
    output.dim (0).set_min (0);
    output.dim (1).set_bounds (0, 10);
    output.unroll (channel);
  }
};

class HarmonyPick : public Generator<HarmonyPick>
{
public:
  Input<float[3]> rgb{ "rgb" };
  Input<float[9]> to_xyz{ "to_xyz" };
  Output<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    Var i;
    const dt::RGB pixel{ max (rgb[0], 0.f), max (rgb[1], 0.f),
                         max (rgb[2], 0.f) };
    const auto luv = dt::xyz_to_ucs_luv (dt::transform (to_xyz, pixel));
    output (i) = (atan2 (luv[2], luv[1]) + pi) / (2.f * pi);
  }
};
}

HALIDE_REGISTER_GENERATOR (HarmonyHistogram, dt_harmony_histogram)
HALIDE_REGISTER_GENERATOR (ColorHarmonizer<false>, dt_colorharmonizer)
HALIDE_REGISTER_GENERATOR (ColorHarmonizer<true>, dt_colorharmonizer_smooth)
HALIDE_REGISTER_GENERATOR (HarmonyPalette, dt_harmony_palette)
HALIDE_REGISTER_GENERATOR (HarmonyPick, dt_harmony_pick)

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
