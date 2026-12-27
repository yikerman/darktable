/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bspline.h"
#include "noise.h"
#include "pointwise.h"
#include "rgb_norms.h"
#include "yrg.h"

#include <cfloat>

namespace
{
using namespace Halide;
using dt::RGB;

constexpr float norm_min = 0x1p-16f;

static Expr
_sum_squares (const RGB &v)
{
  return v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
}

struct Spline
{
  GeneratorInput<float> gray{ "gray" }, black{ "black" }, range{ "range" },
      power{ "power" };
  GeneratorInput<float> toe{ "toe" }, shoulder{ "shoulder" };
  GeneratorInput<int> rational_toe{ "rational_toe" },
      rational_shoulder{ "rational_shoulder" };
  GeneratorInput<float> slope{ "slope" }, intercept{ "intercept" };
  GeneratorInput<float[2]> a{ "a" }, b{ "b" };

  Expr
  encode (Expr v, Expr floor) const
  {
    return clamp ((log (max (v, FLT_MIN) / gray) / .6931471805599453f - black)
                      / range,
                  floor, 1.f);
  }

  Expr
  end (Expr x, int i) const
  {
    const Expr knot = i == 0 ? toe : shoulder;
    const Expr span = i == 0 ? -knot : 1.f - knot;
    const Expr t = clamp ((x - knot) / span, 0.f, 1.f);
    const Expr polynomial = t * (slope * span + t * t * (a[i] + b[i] * t));
    const Expr r = t * (1.f + t * b[i]);
    const Expr rational = slope * span * r / (1.f + r * a[i]);
    return intercept + slope * knot
           + select ((i == 0 ? rational_toe : rational_shoulder) != 0,
                     rational, polynomial);
  }

  Expr
  value (Expr x) const
  {
    return select (x<toe, end (x, 0), x> shoulder, end (x, 1),
                   intercept + x * slope);
  }
  Expr
  map (Expr x, Expr low, Expr high) const
  {
    const Expr y = value (x);
    return pow (clamp (y, low, high), power);
  }
};

struct Norm
{
  GeneratorInput<int> method{ "method" };
  dt::LinearLuminance luminance;

  Expr
  operator() (const RGB &v) const
  {
    // filmic's power norm uses absolute cubes, unlike dt_iop_rgb_norms_t
    const Expr sum = _sum_squares (v);
    Expr cubes = 0.f;
    for (const auto &channel : v)
      cubes += channel * channel * abs (channel);
    return select (method == 1, max (v[0], v[1], v[2]), method == 3,
                   cubes / max (sum, 1e-12f), method == 4,
                   sqrt (sum) * .5773502691896258f, luminance (v));
  }
};

struct Legacy
{
  GeneratorInput<float> sigma_toe{ "sigma_toe" },
      sigma_shoulder{ "sigma_shoulder" };
  GeneratorInput<int> first{ "first" }, renormalize{ "renormalize" };

  Expr
  desaturate (Expr x, Expr saturation) const
  {
    const Expr k
        = select (first != 0, .5f, .5f / sqrt (max (saturation, FLT_MIN)));
    const Expr ends = exp (-x * x / sigma_toe * k)
                      + exp (-(1.f - x) * (1.f - x) / sigma_shoulder * k);
    return select (first != 0, 1.f - clamp (ends / saturation, 0.f, 1.f),
                   saturation - ends * saturation);
  }

  RGB
  map (const RGB &rgb, const Spline &curve, const Norm &norm,
       Expr saturation) const
  {
    const Expr floor = select (first != 0, norm_min, 0.f);
    RGB split;
    for (int i = 0; i < 3; i++)
      split[i] = curve.encode (max (rgb[i], norm_min), floor);
    const Expr lum = norm.luminance (split);
    const Expr amount = desaturate (lum, saturation);
    for (auto &v : split)
      v = curve.map (lum + amount * (v - lum), 0.f, 1.f);

    const Expr source = max (norm (rgb), norm_min);
    const Expr exposure = curve.encode (source, floor);
    const Expr sat = desaturate (exposure, saturation);
    const Expr display = curve.map (exposure, 0.f, 1.f);
    RGB ratios, scaled;
    for (int i = 0; i < 3; i++)
      ratios[i] = rgb[i] / source;
    const Expr offset = min (0.f, ratios[0], ratios[1], ratios[2]);
    for (int i = 0; i < 3; i++)
      {
        ratios[i] -= offset;
        scaled[i] = ratios[i] * exposure;
        ratios[i] = max (ratios[i] + (1.f - ratios[i]) * (1.f - sat), 0.f);
      }
    const Expr gray = norm.luminance (scaled);
    const Expr value = select (
        renormalize != 0, display / max (norm (ratios), norm_min), display);
    const Expr peak = max (ratios[0], ratios[1], ratios[2]) * value;
    // below -50% the v2/v3 square root produced NaN, which the final clamp
    // mapped to black
    const Expr black = first == 0 && saturation < 0.f;
    RGB result;
    for (int i = 0; i < 3; i++)
      {
        const Expr v1 = (gray + sat * (scaled[i] - gray)) / exposure * display;
        const Expr clipped
            = clamp (max (ratios[i] + (1.f - peak), 0.f) * value, 0.f, 1.f);
        result[i] = select (black, 0.f, norm.method == 0, split[i], first != 0,
                            v1, peak > 1.f, clipped, ratios[i] * value);
      }
    return result;
  }
};

struct Display
{
  GeneratorInput<float> minimum{ "minimum" }, maximum{ "maximum" };
  GeneratorInput<float> black{ "display_black" }, white{ "display_white" };
  GeneratorInput<int> mix_channels{ "mix_channels" };
  GeneratorInput<float[9]> from_pipe{ "from_pipe" }, to_pipe{ "to_pipe" };
  GeneratorInput<float[9]> from_target{ "from_target" },
      to_target{ "to_target" };

  static constexpr float red = .21902143f, green = .54371398f;
  static constexpr float cie_2006 = 1.05785528f;

  // intersect the hue ray with the six faces of the target RGB cube
  // using the equations in tools/derive_filmic_v6_gamut_mapping.py
  Expr
  limit (Expr chroma, Expr y, Expr dr, Expr dg) const
  {
    constexpr float eps = 1e-3f;
    const Expr max_y = cie_2006 * white;
    const Expr delta = max (max_y - y, 0.f);
    const Expr Y = select (delta < eps, (1.f - eps) * max_y, y);
    const Expr term = white * (.68285981628866f * dr + .482137060515464f * dg);
    for (int i = 0; i < 3; i++)
      {
        const Expr l = to_target[i], m = to_target[i + 3],
                   s = to_target[i + 6];
        const Expr slope
            = l * (.979381443298969f * dr + .391752577319588f * dg)
              + m * (.0206185567010309f * dr + .608247422680412f * dg)
              - s * (dr + dg);
        const Expr base = l + .856492345150334f * m + .554995960637719f * s;
        const Expr lower = -.427506877216495f * base / slope;
        chroma = min (chroma,
                      select (slope != 0.f && lower >= 0.f, lower, FLT_MAX));

        // near display white, taper each upper bound to zero chroma
        const Expr upper = -.427506877216495f
                           * (Y * base - .988237752433297f * white)
                           / (Y * slope - term);
        const Expr bound
            = select (slope == 0.f || Y <= term / slope, FLT_MAX, upper);
        const Expr tapered
            = select (delta < eps, delta / (eps * max_y) * bound, bound);
        chroma = min (chroma, select (tapered >= 0.f, tapered, FLT_MAX));
      }
    return chroma;
  }

  RGB
  gamut (const RGB &source, const RGB &mapped, Expr saturation,
         Expr cap_chroma) const
  {
    const RGB orig = dt::lms_to_yrg (dt::transform (from_pipe, source));
    const RGB out = dt::lms_to_yrg (dt::transform (from_pipe, mapped));
    const Expr r = orig[1] - red, g = orig[2] - green;
    const Expr c = sqrt (r * r + g * g);
    const Expr dr = select (c != 0.f, r / c, 1.f),
               dg = select (c != 0.f, g / c, 0.f);
    const Expr r2 = out[1] - red, g2 = out[2] - green;
    const Expr c2 = sqrt (r2 * r2 + g2 * g2);
    const Expr low = cie_2006 * black, high = cie_2006 * white;
    const Expr y = clamp (out[0], low, high);
    const Expr original = c * orig[0];
    const Expr current = select (cap_chroma, min (c, c2), c2) * y;
    const Expr adjusted = select (
        y > orig[0] && current > original, .5f * (original + current),
        (saturation > 0.f && current < original) || saturation < 0.f,
        current + saturation * (original - current), current);
    Expr chroma = select (y > 0.f, max (adjusted / y, 0.f), 0.f);

    // preserve the original hue inside the Filmlight chromaticity triangle
    const Expr u = red + chroma * dr, v = green + chroma * dg;
    chroma = select (u < 0.f, min (chroma, -red / dr), chroma);
    chroma = select (v < 0.f, min (chroma, -green / dg), chroma);
    chroma = select (u + v > 1.f,
                     min (chroma, (1.f - red - green) / (dr + dg)), chroma);
    const auto target = [&] (Expr Y, Expr C)
      {
        return dt::transform (
            to_target, dt::yrg_to_lms ({ Y, red + C * dr, green + C * dg }));
      };
    RGB bright = target (y, chroma);
    const Expr offset = max (0.f, -min (bright[0], bright[1], bright[2]));
    for (auto &value : bright)
      value += offset;
    const Expr luminance
        = dt::lms_luminance (dt::transform (from_target, bright));
    const Expr final_y = clamp (.5f * (y + luminance), low, high);
    RGB result = target (final_y, limit (chroma, final_y, dr, dg));
    for (auto &value : result)
      value = clamp (value, 0.f, white);
    const RGB pipe
        = dt::transform (to_pipe, dt::transform (from_target, result));
    return pipe;
  }

  RGB
  map (const RGB &rgb, const Spline &curve, const Norm &norm,
       Expr saturation) const
  {
    // clamp the norm before taking ratios so clipped highlights cannot turn
    // darker
    const Expr source = clamp (norm (rgb), minimum, maximum);
    const Expr value = curve.map (curve.encode (source, 0.f), black, white);
    RGB mapped;
    for (int i = 0; i < 3; i++)
      {
        const Expr channel
            = curve.map (curve.encode (rgb[i], 0.f), 0.f, white);
        const Expr scaled = rgb[i] / source * value;
        mapped[i] = select (mix_channels != 0,
                            (.5f - saturation) * channel
                                + (.5f + saturation) * scaled,
                            norm.method == 0, channel, scaled);
      }
    return gamut (rgb, mapped, select (mix_channels != 0, 0.f, saturation),
                  mix_channels != 0 || norm.method == 0);
  }
};

template <typename Mapping>
class FilmicRGB : public Generator<FilmicRGB<Mapping>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  Spline spline;
  GeneratorInput<float> saturation{ "saturation" };
  Mapping mapping;
  Norm norm;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const RGB rgb = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const RGB out = mapping.map (rgb, spline, norm, saturation);
    output (x, y, c) = mux (c, { out[0], out[1], out[2], input (x, y, 3) });
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};

class FilmicGraph : public Generator<FilmicGraph>
{
public:
  Spline curve;
  GeneratorInput<float> saturation{ "saturation" };
  Legacy legacy;
  Input<int> mapping{ "mapping" };
  Output<Buffer<float, 2>> graph{ "graph" };

  void
  generate ()
  {
    Var i, c;
    const Expr t = cast<float> (i) / 255.f;
    const Expr x = select (
        i < 256, pow (t, 2.4f), i == 256, 0.f, i == 257, curve.toe, i == 258,
        -curve.black / curve.range, i == 259, curve.shoulder, i == 260, 1.f,
        (cast<float> (i - 277) - curve.black) / curve.range);
    const Expr v = select (i < 256 && mapping != 0, curve.encode (x, 0.f), x);
    const Expr y = curve.value (v);
    graph (i, c) = mux (c, { v, y, pow (max (y, 0.f), curve.power),
                             legacy.desaturate (v, saturation) });
    graph.bound (i, 0, 294).bound (c, 0, 4).unroll (c);
  }
};

class FilmicPick : public Generator<FilmicPick>
{
public:
  Input<float[3]> rgb{ "rgb" };
  Norm norm;
  Output<Buffer<float, 1>> gray{ "gray" };
  void
  generate ()
  {
    Var i;
    gray (i) = norm ({ rgb[0], rgb[1], rgb[2] });
  }
};

struct HighlightMask
{
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float> normalize{ "normalize" }, feather{ "feather" };

  Expr
  argument (Expr x, Expr y) const
  {
    const RGB rgb = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    return feather - sqrt (_sum_squares (rgb)) * normalize;
  }

  Expr
  weight (Expr x, Expr y) const
  {
    // a 0.25 EV transition gives 2^48 at black, beyond the range of
    // the integer exponent in Halide's vector exp
    const Expr a = argument (x, y);
    const Expr e = exp (.6931471805599453f * clamp (a, -126.f, 126.f));
    return select (a > 126.f, 0.f, 1.f / (1.f + e));
  }
};

class FilmicMask : public Generator<FilmicMask>
{
public:
  HighlightMask mask;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c)
        = select (c == 3, mask.input (x, y, 3), mask.weight (x, y));
    dt::schedule_rgba (get_target (), mask.input, output, x, y, c);
  }
};

class FilmicClipping : public Generator<FilmicClipping>
{
public:
  HighlightMask mask;
  Output<Buffer<int, 0>> clipped{ "clipped" };

  void
  generate ()
  {
    dt::interleaved_rgba (mask.input);
    RDom rx (mask.input.dim (0).min (), mask.input.dim (0).extent ());
    RDom ry (mask.input.dim (1).min (), mask.input.dim (1).extent ());
    Var x;
    Func column;
    column (x) = sum (select (mask.argument (x, ry) < 4.f, 1, 0));
    clipped () = sum (column (rx));
    column.compute_root ();
    if (get_target ().has_gpu_feature ())
      {
        Var xi;
        column.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
        clipped.gpu_single_thread ();
      }
    else
      column
          .vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (x);
  }
};

class FilmicInpaint : public Generator<FilmicInpaint>
{
public:
  HighlightMask source;
  Input<float> noise_level{ "noise_level" }, threshold{ "threshold" };
  Input<int> distribution{ "distribution" };
  Output<Buffer<float, 3>> mask{ "mask" }, output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    mask (x, y, c) = source.weight (x, y);
    mask.dim (2).set_bounds (0, 1);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        mask.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      mask.vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);

    dt::NoiseState state = dt::noise_state (y, x);
    std::array<Expr, 6> random;
    for (auto &v : random)
      v = dt::xoshiro128plus (state);
    const Expr weight = mask (x, y, 0);
    RGB painted;
    for (int i = 0; i < 3; i++)
      {
        // the SIMD Gaussian path draws three radii then three angles, Poisson
        // draws pairs
        const Expr u1 = select (distribution == 2, random[2 * i], random[i]);
        const Expr u2
            = select (distribution == 2, random[2 * i + 1], random[i + 3]);
        const Expr mu = source.input (x, y, i);
        const Expr sigma = mu * noise_level / threshold;
        const Expr gaussian = dt::box_muller (u1, u2, i == 1 ? 0 : 1) * sigma;
        const Expr r = gaussian + 2.f * sqrt (max (mu + .375f, 0.f));
        const Expr noise
            = select (distribution == 0, mu + 2.f * (random[i] - .5f) * sigma,
                      distribution == 1, mu + gaussian,
                      .25f * (r * r - sigma * sigma) - .375f);
        painted[i] = max (mu * (1.f - weight) + weight * noise, 0.f);
      }
    output (x, y, c) = mux (
        c, { painted[0], painted[1], painted[2], source.input (x, y, 3) });
    dt::schedule_rgba (get_target (), source.input, output, x, y, c);
  }
};

class FilmicRatios : public Generator<FilmicRatios>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const RGB rgb = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    // Poisson reconstruction can produce finite samples whose squares
    // overflow. normalize these before forming the sum of squares
    const Expr peak = max (abs (rgb[0]), abs (rgb[1]), abs (rgb[2]));
    const Expr scale = select (peak > 0x1p63f, peak, 1.f);
    RGB scaled;
    for (int i = 0; i < 3; ++i)
      scaled[i] = strict_float (rgb[i] / scale);
    const Expr norm = max (sqrt (_sum_squares (scaled)) * scale, norm_min);
    // carry the norm unchanged through the scales, alpha stays with the
    // reconstruction
    output (x, y, c) = select (c == 3, norm, input (x, y, c) / norm);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

static Expr
_stronger (Expr a, Expr b)
{
  return select (abs (a) > abs (b), a, b);
}

class FilmicWavelet : public Generator<FilmicWavelet>
{
public:
  Input<Buffer<float, 3>> detail{ "detail" }, mask{ "mask" },
      previous{ "previous" };
  Input<int> step{ "step" }, last{ "last" }, ratios{ "ratios" };
  Input<float> texture{ "texture" }, color{ "color" }, bloom{ "bloom" };
  Output<Buffer<float, 3>> low{ "low" }, output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    mask.dim (2).set_bounds (0, 1);
    const Region bounds
        = { { detail.dim (0).min (), detail.dim (0).extent () },
            { detail.dim (1).min (), detail.dim (1).extent () } };
    const auto blur = [&] (const Func &image, Expr stride, Func destination)
      {
        const Func edge = BoundaryConditions::repeat_edge (image, bounds);
        Func vertical;
        vertical (x, y, c) = dt::bspline5 (edge, x, y, c, 0, stride);
        const Func columns
            = BoundaryConditions::repeat_edge (vertical, bounds);
        if (get_target ().has_gpu_feature ())
          {
            Var xi, yi;
            vertical.compute_root ().bound (c, 0, 3).unroll (c).gpu_tile (
                x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
          }
        else
          vertical.compute_at (destination, y)
              .vectorize (x, get_target ().natural_vector_size<float> (),
                          TailStrategy::GuardWithIf);
        Func blurred;
        blurred (x, y, c) = dt::bspline5 (columns, x, y, c, stride, 0);
        return blurred;
      };
    Func source, high;
    source (x, y, c) = detail (x, y, c);
    const Func coarse = blur (source, step, low);
    low (x, y, c)
        = select (c == 3, detail (x, y, 3), coarse (x, y, min (c, 2)));
    high (x, y, c) = source (x, y, c) - low (x, y, c);
    // compatibility with filmic RGB requires clipping negative high
    // frequencies in both passes
    const Func fine = blur (high, 1, output);
    const Expr gray_texture = _stronger (
        _stronger (high (x, y, 0), high (x, y, 1)), high (x, y, 2));
    const Expr gray_detail
        = (fine (x, y, 0) + fine (x, y, 1) + fine (x, y, 2)) / 3.f;
    const Expr gray = (1.f - texture) * gray_detail + texture * gray_texture;
    const Expr residual
        = (low (x, y, 0) + low (x, y, 1) + low (x, y, 2)) / 3.f;
    const Expr alpha = mask (x, y, 0);
    RGB result;
    for (int i = 0; i < 3; i++)
      {
        const Expr channel
            = (1.f - texture) * fine (x, y, i) + texture * high (x, y, i);
        const Expr features = select (ratios != 0, .5f * (channel + gray),
                                      color * channel + (1.f - color) * gray);
        const Expr base
            = select (ratios != 0, low (x, y, i),
                      color * low (x, y, i) + (1.f - color) * residual);
        const Expr start
            = select (step == 1, max (detail (x, y, i) * (1.f - alpha), 0.f),
                      previous (x, y, i));
        const Expr value
            = start
              + alpha * (bloom * features + select (last != 0, base, 0.f));
        result[i] = select (last != 0 && ratios != 0,
                            clamp (value, 0.f, 1.f) * detail (x, y, 3), value);
      }
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], previous (x, y, 3) });
    dt::schedule_rgba (get_target (), detail, low, x, y, c);
    dt::schedule_rgba (get_target (), previous, output, x, y, c);
  }
};

using Filmic = FilmicRGB<Display>;
using LegacyFilmic = FilmicRGB<Legacy>;
}

HALIDE_REGISTER_GENERATOR (Filmic, dt_filmicrgb)
HALIDE_REGISTER_GENERATOR (FilmicGraph, dt_filmicrgb_graph)
HALIDE_REGISTER_GENERATOR (FilmicPick, dt_filmicrgb_pick)
HALIDE_REGISTER_GENERATOR (LegacyFilmic, dt_filmicrgb_legacy)
HALIDE_REGISTER_GENERATOR (FilmicMask, dt_filmicrgb_mask)
HALIDE_REGISTER_GENERATOR (FilmicClipping, dt_filmicrgb_clipping)
HALIDE_REGISTER_GENERATOR (FilmicInpaint, dt_filmicrgb_inpaint)
HALIDE_REGISTER_GENERATOR (FilmicRatios, dt_filmicrgb_ratios)
HALIDE_REGISTER_GENERATOR (FilmicWavelet, dt_filmicrgb_wavelet)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
