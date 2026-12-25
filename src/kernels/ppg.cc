/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ppg.h"
#include "cfa.h"
#include "pointwise.h"

#include <array>
#include <cstdlib>

namespace
{
using namespace Halide;

static Expr
_median (Func raw, Expr x, Expr y, Expr threshold)
{
  std::array<Expr, 9> values;
  Expr count = 0;
  int k = 0;
  for (int j = -2; j <= 2; j++)
    for (int i = std::abs (j) - 2; i <= 2 - std::abs (j); i += 2)
      {
        const Expr sample = raw (x + i, y + j);
        const Expr near = abs (sample - raw (x, y)) < threshold;
        count += select (near, 1, 0);
        values[k++] = select (near, sample, sample + 64.f);
      }

  // an isolated sample uses the middle of the nine ranked values, undoing the
  // offset
  for (int i = 0; i < 5; i++)
    for (int j = i + 1; j < 9; j++)
      {
        const Expr a = values[i], b = values[j];
        values[i] = min (a, b);
        values[j] = max (a, b);
      }
  return select (count == 1, values[4] - 64.f,
                 mux ((count - 1) / 2, { values[0], values[1], values[2],
                                         values[3], values[4] }));
}

class DemosaicPpg : public Generator<DemosaicPpg>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<uint32_t> filters{ "filters" };
  Input<float> threshold{ "threshold" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func raw, color, edge, median, samples;
    const Func source = BoundaryConditions::repeat_edge (input);
    raw (x, y) = source (x, y, 0);
    color (x, y) = dt::bayer_color (x, y, filters);
    edge (x, y) = min (x - input.dim (0).min (), input.dim (0).max () - x,
                       y - input.dim (1).min (), input.dim (1).max () - y);
    const Expr green = (color (x, y) & 1) != 0;
    median (x, y) = select (green && edge (x, y) >= 3,
                            _median (raw, x, y, threshold), raw (x, y));
    samples (x, y) = select (threshold > 0.f, median (x, y), raw (x, y));
    const dt::Ppg ppg (x, y, c, raw, color, edge, samples);
    output (x, y, c) = select (c == 3, 1.f, ppg.pixel);

    input.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    Var xi, yi;
    if (get_target ().has_gpu_feature ())
      {
        for (Func f : { median, ppg.green })
          f.compute_root ().gpu_tile (x, y, xi, yi, 16, 16,
                                      TailStrategy::GuardWithIf);
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      {
        const int lanes = get_target ().natural_vector_size<float> ();
        output.tile (x, y, xi, yi, 128, 64, TailStrategy::GuardWithIf)
            .vectorize (xi, lanes, TailStrategy::GuardWithIf)
            .parallel (y);
        for (Func f : { median, ppg.green })
          f.compute_at (output, x).vectorize (x, lanes,
                                              TailStrategy::GuardWithIf);
      }
  }
};

class DemosaicPassthrough : public Generator<DemosaicPassthrough>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<int> color{ "color" };
  Input<float[12]> camera{ "camera" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr site = sensor.color (x, y), sample = input (x, y, 0);
    // each sensor color contributes one column, as in dt_demosaic_vng
    std::array<Expr, 3> rgb;
    for (int k = 0; k < 3; k++)
      rgb[k] = select (color != 0,
                       mux (site, { camera[k], camera[3 + k], camera[6 + k],
                                    camera[9 + k] })
                           * sample,
                       sample);
    output (x, y, c) = mux (c, { rgb[0], rgb[1], rgb[2], 1.f });

    input.dim (2).set_bounds (0, 1).set_stride (1);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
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
  }
};
}

HALIDE_REGISTER_GENERATOR (DemosaicPpg, dt_demosaic_ppg)
HALIDE_REGISTER_GENERATOR (DemosaicPassthrough, dt_demosaic_passthrough)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
