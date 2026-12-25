/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gain_map.h"

namespace
{
using namespace Halide;

template <int N, typename Output>
void
_schedule (const Target &target, Output &output, Var x, Var y, Var c)
{
  output.dim (0).set_stride (N);
  output.dim (2).set_bounds (0, N).set_stride (1);
  output.bound (c, 0, N).reorder (c, x, y).unroll (c);
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    output
        .vectorize (x, target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

Expr
_phase (Expr x, Expr y, Expr left, Expr top)
{
  return ((x + left) & 1) + 2 * ((y + top) & 1);
}

class SensorCodes : public Generator<SensorCodes>
{
public:
  Input<Buffer<uint16_t, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = cast<float> (input (x, y, c));
    input.dim (2).set_bounds (0, 1).set_stride (1);
    _schedule<1> (get_target (), output, x, y, c);
  }
};

template <int N> class RawPrepare : public Generator<RawPrepare<N>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<int> dx{ "dx" }, dy{ "dy" }, left{ "left" }, top{ "top" };
  GeneratorInput<float[4]> black{ "black" }, range{ "range" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // the black level belongs to a sensor site even on a scaled crop
    const Expr site = N == 1 ? _phase (x, y, left, top) : Expr (c);
    const Expr sample = input (x + dx, y + dy, c);
    const Expr base = mux (site, { black[0], black[1], black[2], black[3] });
    const Expr span = mux (site, { range[0], range[1], range[2], range[3] });
    // correct the quotient before demosaicing compares nearby gradients
    const Expr n = sample - base, reciprocal = 1.f / span;
    const Expr q = n * reciprocal;
    const Expr residual = fma (-q, span, n);
    output (x, y, c) = strict_float (fma (residual, reciprocal, q));
    input.dim (0).set_stride (N);
    input.dim (2).set_bounds (0, N).set_stride (1);
    _schedule<N> (this->get_target (), output, x, y, c);
  }
};

class GainMap : public Generator<GainMap>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 3>[4]> map{ "map" };
  Input<int> dx{ "dx" }, dy{ "dy" }, left{ "left" }, top{ "top" };
  Input<float> width{ "width" }, height{ "height" }, ox{ "ox" }, oy{ "oy" },
      sx{ "sx" }, sy{ "sy" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr u = ((x + dx) / width - ox) * sx;
    const Expr v = ((y + dy) / height - oy) * sy;
    std::vector<Expr> gains;
    for (int i = 0; i < 4; i++)
      {
        map[i].dim (0).set_min (0);
        map[i].dim (1).set_min (0);
        gains.push_back (dt::sample_gain_map (map[i], u, v, 0));
      }
    output (x, y, c) = input (x, y, c) * mux (_phase (x, y, left, top), gains);
    _schedule<1> (get_target (), output, x, y, c);
  }
};

using Mosaic = RawPrepare<1>;
using Linear = RawPrepare<4>;
}

HALIDE_REGISTER_GENERATOR (SensorCodes, dt_sensor_codes)
HALIDE_REGISTER_GENERATOR (Mosaic, dt_rawprepare_mosaic)
HALIDE_REGISTER_GENERATOR (Linear, dt_rawprepare_linear)
HALIDE_REGISTER_GENERATOR (GainMap, dt_rawprepare_gain)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
