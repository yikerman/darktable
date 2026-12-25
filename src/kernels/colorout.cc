/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "hdr.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using dt::RGB;

struct Linear
{
  RGB
  operator() (const RGB &v) const
  {
    return v;
  }
};

struct Shaper
{
  GeneratorInput<Buffer<float, 1>[3]> lut{ "lut" };
  GeneratorInput<float[9]> coeff{ "coeff" };

  RGB
  operator() (const RGB &v) const
  {
    return dt::apply_trc (v, lut, coeff);
  }
};

struct Encoding
{
  GeneratorInput<int> transfer{ "transfer" }, check{ "check" };
  GeneratorInput<float> lower{ "lower" };
  GeneratorInput<float[3]> high{ "high" };
  GeneratorInput<float> tolerance{ "tolerance" }, black{ "black" };

  // dt_color_range_fit() before the transfer function clips the signal
  Expr
  fit (const RGB &linear) const
  {
    const Expr hlg
        = transfer == DT_HDR_HLG_REC2020 || transfer == DT_HDR_HLG_P3;
    const Expr scale
        = select (hlg && max (linear[0], linear[1], linear[2]) > 0.f,
                  dt::hdr_scale (linear, transfer), 1.f);
    const Expr slack
        = tolerance * max (linear[0], linear[1], linear[2], 0.f) + black;
    Expr bright = cast<bool> (0), dark = 0, negative = cast<bool> (0);
    for (int i = 0; i < 3; i++)
      {
        bright = bright || linear[i] * scale > high[i];
        dark += select (linear[i] <= lower, 1, 0);
        negative = negative || linear[i] < -slack;
      }
    return select (check == 0, 0.f, bright, -1.f, dark == 3, -2.f, negative,
                   -3.f, 0.f);
  }
};

template <typename Curve> class ColorOut : public Generator<ColorOut<Curve>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float[9]> matrix{ "matrix" };
  Curve curve;
  Encoding encode;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const RGB xyz = dt::lab_to_xyz (
        { input (x, y, 0), input (x, y, 1), input (x, y, 2) });
    const RGB linear = dt::transform (matrix, xyz);
    const RGB result = dt::encode_hdr (curve (linear), encode.transfer);
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], encode.fit (linear) });
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};

// LittleCMS supplies linear values when the delivery uses PQ or HLG
class EncodeHDR : public Generator<EncodeHDR>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Encoding encode;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const RGB linear = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    const RGB result = dt::encode_hdr (linear, encode.transfer);
    output (x, y, c)
        = mux (c, { result[0], result[1], result[2], encode.fit (linear) });
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
// display masks and warnings are side outputs. never alias the fourth sample.
class GamutFlags : public Generator<GamutFlags>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, roundtrip{ "roundtrip" };
  Input<int> lab{ "lab" };
  Encoding encode;
  Output<Buffer<uint8_t, 3>> flags{ "flags" };

  void
  generate ()
  {
    Var x, y, c;
    const RGB v = { input (x, y, 0), input (x, y, 1), input (x, y, 2) };
    Expr error = 0.f;
    for (int i = 0; i < 3; ++i)
      {
        const Expr delta = v[i] - roundtrip (x, y, i);
        error += delta * delta;
      }
    // relative Lab round-trip threshold from common/color_output.c:28-31
    const Expr icc = select (v[0] > encode.high[0], 1, v[0] <= encode.lower, 2,
                             error <= 25.f, 0, 3);
    flags (x, y, c)
        = cast<uint8_t> (select (lab != 0, icc, cast<int> (-encode.fit (v))));
    dt::interleaved_rgba (input);
    dt::interleaved_rgba (roundtrip);
    flags.dim (2).set_bounds (0, 1).set_stride (1);
    flags.bound (c, 0, 1).reorder (c, x, y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        flags.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      flags
          .vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
    flags.specialize (lab != 0);
  }
};

class RestoreAlpha : public Generator<RestoreAlpha>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, original{ "original" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = select (c == 3, original (x, y, 3), input (x, y, c));
    dt::interleaved_rgba (original);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class InkFraction : public Generator<InkFraction>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // LittleCMS TYPE_CMYK_FLT uses percentages, including K
    output (x, y, c) = input (x, y, c) * .01f;
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

}

HALIDE_REGISTER_GENERATOR (ColorOut<Linear>, dt_colorout_linear)
HALIDE_REGISTER_GENERATOR (ColorOut<Shaper>, dt_colorout_shaper)
HALIDE_REGISTER_GENERATOR (EncodeHDR, dt_colorout_hdr)
HALIDE_REGISTER_GENERATOR (GamutFlags, dt_gamut_flags)
HALIDE_REGISTER_GENERATOR (RestoreAlpha, dt_restore_alpha)
HALIDE_REGISTER_GENERATOR (InkFraction, dt_ink_fraction)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
