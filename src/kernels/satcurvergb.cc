/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "gamut.h"
#include "guided_filter.h"
#include "jzazbz.h"
#include "pointwise.h"
#include "reduction.h"
#include "ucs.h"

#include <type_traits>

namespace
{
using namespace Halide;
using dt::RGB;

struct Source
{
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> gamut{ "gamut" };
  GeneratorInput<float[9]> from_pipe{ "from_pipe" };
  GeneratorInput<float> white{ "white" };

  RGB
  xyz (Expr x, Expr y)
  {
    RGB rgb;
    for (int i = 0; i < 3; i++)
      rgb[i] = max (input (x, y, i), 0.f);
    return dt::transform (from_pipe, rgb);
  }

  Expr
  limit (Expr h)
  {
    return max (dt::lookup_gamut (gamut, h), FLT_MIN);
  }

  Expr
  ucs_limit (Expr j, Expr h)
  {
    // the saturation curve uses J divided by reference white in this fit
    const Expr c = dt::ucs_chroma (j / white, limit (h), white);
    return max (dt::ucs_saturation (c, dt::ucs_brightness (j, c)), FLT_MIN);
  }

  Expr
  ucs_coordinate (const RGB &jch)
  {
    const Expr brightness = dt::ucs_brightness (jch[0], jch[1]);
    return dt::ucs_saturation (jch[1], brightness)
           / ucs_limit (jch[0], jch[2]);
  }
};

struct JzPixel
{
  Expr j, c, h, limit, coordinate;

  JzPixel (Source &source, const RGB &xyz)
  {
    const RGB jab = dt::xyz_to_jzazbz (xyz);
    j = jab[0];
    c = sqrt (jab[1] * jab[1] + jab[2] * jab[2]);
    h = atan2 (jab[2], jab[1]);
    limit = source.limit (h);
    coordinate = select (j > 0.f, c / j, 0.f) / limit;
  }

  RGB
  apply (Expr saturation, Expr brilliance) const
  {
    const Expr s
        = dt::soft_clip (max (coordinate * saturation, 0.f), .8f, 1.f) * limit;
    const Expr radius = sqrt (j * j + c * c);
    const Expr J = radius / sqrt (1.f + s * s);
    const Expr C = dt::clip_jz_chroma (J, J * s, cos (h), sin (h));
    const Expr final_j = J * brilliance;
    const Expr final_c
        = dt::clip_jz_chroma (final_j, C * brilliance, cos (h), sin (h));
    return dt::jzazbz_to_xyz (
        { final_j, final_c * cos (h), final_c * sin (h) });
  }
};

static RGB
_apply_ucs (Source &source, const RGB &jch, Expr saturation, Expr brilliance)
{
  const Expr b = dt::ucs_brightness (jch[0], jch[1]);
  const Expr limit = source.ucs_limit (jch[0], jch[2]);
  const Expr s
      = dt::soft_clip (max (dt::ucs_saturation (jch[1], b) * saturation, 0.f),
                       .8f * limit, limit);
  const Expr C = max (s * b * brilliance, 0.f), B = max (b * brilliance, 0.f);
  const Expr new_limit = source.ucs_limit (dt::ucs_lightness (B, C), jch[2]);
  const Expr out = B
                   * dt::soft_clip (dt::ucs_saturation (C, B), .8f * new_limit,
                                    new_limit);
  return dt::ucs_to_xyz ({ dt::ucs_lightness (B, out), out, jch[2] },
                         source.white);
}

static Expr
_smoothstep (Expr low, Expr high, Expr x)
{
  const Expr t = clamp ((x - low) / max (high - low, 1e-6f), 0.f, 1.f);
  return t * t * (3.f - 2.f * t);
}

struct Jz
{
};
struct UCS
{
};

struct Guided
{
  GeneratorInput<int> radius{ "radius" };
  GeneratorInput<float> feathering{ "feathering" };
  GeneratorInput<float> protect_from{ "protect_from" },
      protect_to{ "protect_to" }, noise{ "noise" };

  void
  evaluate (const Target &target, Source &source, const RGB &jch, Var x, Var y,
            Expr &coordinate, Expr &damping)
  {
    Var c;
    Func guide, raw;
    const Expr scale = 1.f / max (source.white, 1e-6f);
    guide (x, y, c) = mux (c, { jch[0] * scale, jch[1] * cos (jch[2]) * scale,
                                jch[1] * sin (jch[2]) * scale,
                                source.ucs_coordinate (jch) });
    raw (x, y) = guide (x, y, 3);
    if (target.has_gpu_feature ())
      dt::schedule_channels (target, guide, x, y, c, 4);
    else
      guide.compute_root ()
          .bound (c, 0, 4)
          .reorder (c, x, y)
          .unroll (c)
          .vectorize (x, target.natural_vector_size<float> (),
                      TailStrategy::PredicateStores)
          .parallel (y);

    const Func filtered = dt::guided_filter (
        target, source.input, guide, raw, radius, feathering, 1.f, 0.f, 1.f);
    // the same correction contributes to all nine neighboring noise estimates
    Func correction;
    const Expr column = min (x, source.input.dim (0).max ());
    correction (x, y) = filtered (column, y) - raw (column, y);
    correction.compute_root ();
    if (target.has_gpu_feature ())
      {
        Var xi, yi;
        correction.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      correction
          .vectorize (x, target.natural_vector_size<float> (),
                      TailStrategy::PredicateStores)
          .parallel (y);

    const Expr value = raw (column, y);
    const Expr weight = _smoothstep (protect_from, protect_to, value);
    coordinate = value + weight * correction (column, y);
    Expr residual = 0.f, edge = 0.f;
    for (int dy = -1; dy <= 1; dy++)
      for (int dx = -1; dx <= 1; dx++)
        {
          const Expr i = clamp (x + dx, source.input.dim (0).min (),
                                source.input.dim (0).max ());
          const Expr j = clamp (y + dy, source.input.dim (1).min (),
                                source.input.dim (1).max ());
          const Expr diff = correction (i, j);
          residual += diff * diff;
          for (int ch = 0; ch < 3; ch++)
            {
              const Expr d = guide (i, j, ch) - guide (column, y, ch);
              edge += d * d;
            }
        }
    const Expr confidence = _smoothstep (.0005f, .01f, residual / 9.f)
                            * (1.f - _smoothstep (.0005f, .01f, edge / 27.f));
    damping = clamp (noise * confidence, 0.f, 1.f);
  }
};

template <typename Mode> class SatCurve : public Generator<SatCurve<Mode>>
{
public:
  Source source;
  GeneratorInput<float[9]> to_pipe{ "to_pipe" };
  GeneratorInput<Buffer<float, 1>> sat{ "sat" }, bri{ "bri" };
  GeneratorInput<int> display{ "display" };
  Mode mode;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  Expr
  factor (const GeneratorInput<Buffer<float, 1>> &lut, Expr coordinate,
          Expr damping)
  {
    const Expr change
        = 2.f * clamp (dt::interpolate_lut (lut, coordinate), 0.f, 1.f);
    return 1.f + (1.f - damping) * (change - 1.f);
  }

  void
  generate ()
  {
    Var x, y, c;
    // the end of every row must use the same vector powers as its interior
    const Expr column = min (x, source.input.dim (0).max ());
    const RGB xyz = source.xyz (column, y);
    Expr coordinate, damping = 0.f;
    RGB adjusted;
    if constexpr (std::is_same_v<Mode, Jz>)
      {
        const JzPixel pixel (source, xyz);
        coordinate = pixel.coordinate;
        adjusted = pixel.apply (factor (sat, coordinate, damping),
                                factor (bri, coordinate, damping));
      }
    else
      {
        const RGB jch = dt::xyz_to_ucs (xyz, source.white);
        if constexpr (std::is_same_v<Mode, Guided>)
          mode.evaluate (this->get_target (), source, jch, x, y, coordinate,
                         damping);
        else
          coordinate = source.ucs_coordinate (jch);
        adjusted = _apply_ucs (source, jch, factor (sat, coordinate, damping),
                               factor (bri, coordinate, damping));
      }

    RGB result = dt::transform (to_pipe, adjusted);
    const Expr t = sqrt (clamp (coordinate, 0.f, 1.f));
    for (int i = 0; i < 3; i++)
      result[i] = select (display != 0, 1.f - (i == 1 ? 1.f : .5f) * t,
                          max (result[i], 0.f));
    output (x, y, c) = mux (
        c, { result[0], result[1], result[2], source.input (column, y, 3) });
    const auto target = this->get_target ();
    if (target.has_gpu_feature ())
      dt::schedule_rgba (target, source.input, output, x, y, c);
    else
      {
        dt::interleaved_rgba (source.input);
        dt::interleaved_rgba (output);
        output.bound (c, 0, 4)
            .reorder (c, x, y)
            .unroll (c)
            .vectorize (x, target.template natural_vector_size<float> (),
                        TailStrategy::PredicateStores)
            .parallel (y);
      }
  }
};

class SatCurveGuide : public Generator<SatCurveGuide>
{
public:
  Source source;
  Input<int> ucs{ "ucs" };
  Output<Buffer<float, 1>> raw{ "raw" };

  void
  generate ()
  {
    dt::interleaved_rgba (source.input);
    Var x;
    const RGB xyz = source.xyz (x, 0);
    raw (x) = select (
        ucs != 0, source.ucs_coordinate (dt::xyz_to_ucs (xyz, source.white)),
        JzPixel (source, xyz).coordinate);
  }
};

class SatCurveHistogram : public Generator<SatCurveHistogram>
{
public:
  Source source;
  Input<int> ucs{ "ucs" };
  Output<Buffer<std::uint32_t, 1>> output{ "output" };

  void
  generate ()
  {
    dt::interleaved_rgba (source.input);
    Var i;
    const Expr n = output.dim (0).extent () / 4;
    RDom r (source.input.dim (0).min (), source.input.dim (0).extent (),
            source.input.dim (1).min (), source.input.dim (1).extent ());
    const RGB xyz = source.xyz (r.x, r.y);
    const Expr coordinate = select (
        ucs != 0, source.ucs_coordinate (dt::xyz_to_ucs (xyz, source.white)),
        JzPixel (source, xyz).coordinate);
    Func bins;
    bins (i) = cast<std::uint32_t> (0);
    bins (clamp (cast<int> (coordinate * (n - 1)), 0, n - 1))
        += cast<std::uint32_t> (1);
    output (i) = select (i % 4 == 0, bins (i / 4), cast<std::uint32_t> (0));
    bins.compute_root ();
    dt::schedule_histogram_1d (get_target (), bins, i, r);
    if (get_target ().has_gpu_feature ())
      {
        Var ii;
        output.gpu_tile (i, ii, 128, TailStrategy::GuardWithIf);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (SatCurve<Jz>, dt_satcurvergb_jz)
HALIDE_REGISTER_GENERATOR (SatCurve<UCS>, dt_satcurvergb_ucs)
HALIDE_REGISTER_GENERATOR (SatCurve<Guided>, dt_satcurvergb_guided)
HALIDE_REGISTER_GENERATOR (SatCurveGuide, dt_satcurve_guide)
HALIDE_REGISTER_GENERATOR (SatCurveHistogram, dt_satcurve_histogram)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
