/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gaussian.h"
#include "model_grid.h"
#include "pointwise.h"
#include "reduction.h"
#include <cfloat>

namespace
{
using namespace Halide;

// based on Emil Martinec's defringe algorithm in RawTherapee
class Defringe : public Generator<Defringe>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<int, 1>> offsets{ "offsets" };
  Input<int> neighbors{ "neighbors" }, mode{ "mode" };
  Input<float> threshold{ "threshold" };
  dt::Gaussian gaussian;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = get_target ();
    Func chroma, edge;
    chroma (x, y, c) = input (x, y, c + 1);
    const auto limit
        = [] (Expr v, Expr k) { return dt::LabClamp{ 0 }(v, k + 1); };
    const Func blurred
        = gaussian.blur (device_target, input, chroma, 2, limit);
    const Expr a = chroma (x, y, 0) - blurred (x, y, 0);
    const Expr b = chroma (x, y, 1) - blurred (x, y, 1);
    edge (x, y, c) = a * a + b * b;
    dt::schedule_channels (device_target, edge, x, y, c, 1);

    offsets.dim (0).set_min (0);
    const auto col = [&] (Expr dx)
      { return clamp (x + dx, input.dim (0).min (), input.dim (0).max ()); };
    const auto row = [&] (Expr dy)
      { return clamp (y + dy, input.dim (1).min (), input.dim (1).max ()); };
    const auto sx = [&] (Expr i) { return col (offsets (2 * i)); };
    const auto sy = [&] (Expr i) { return row (offsets (2 * i + 1)); };

    const Expr global = mode == 0;
    const Expr local = mode == 1 && edge (x, y, 0) > max (.1f, threshold);
    const Func total = dt::sum_channels (device_target, input, edge, 1);
    const Expr pixels = input.dim (0).extent () * input.dim (1).extent ();
    const Expr samples = offsets.dim (0).extent () / 2 - neighbors;
    RDom r (neighbors, samples);
    r.where (local);
    Func local_sum;
    local_sum (x, y) = 0.f;
    local_sum (x, y) += edge (sx (r), sy (r), 0);
    constexpr float reference = 33.f;

    // the growing edge uses the most recent local estimate in scan order.
    // scan independent rows, then carry the last estimate across empty rows
    Func estimate, line, carry;
    estimate (x, y)
        = select (local, max (.01f, local_sum (x, y) / samples), 0.f);
    RDom columns (input.dim (0).min (), input.dim (0).extent ());
    RDom rows (input.dim (1).min (), input.dim (1).extent ());
    line (x, y) = 0.f;
    line (columns, y) = select (estimate (columns, y) != 0.f,
                                estimate (columns, y), line (columns - 1, y));
    const Expr last = line (input.dim (0).max (), rows);
    carry (y) = reference;
    carry (rows) = select (last != 0.f, last, carry (rows - 1));
    const Expr recent
        = select (line (x, y) != 0.f, line (x, y), carry (y - 1));
    const Expr average
        = select (global, total (0) / pixels + 10.f * FLT_EPSILON, mode == 1,
                  recent, reference);
    const Expr cutoff
        = max (.1f, select (global || local,
                            4.f * threshold * average / reference, threshold));

    // grow the fringe by one pixel using the center's threshold
    Expr peak = 0.f;
    for (int j = -1; j <= 1; ++j)
      for (int i = -1; i <= 1; ++i)
        peak = max (peak, edge (col (i), row (j), 0));

    RDom p (0, neighbors);
    p.where (peak > cutoff);
    const Expr u = sx (p), v = sy (p);
    const Expr w = 1.f / (edge (u, v, 0) + average);
    Func weighted;
    weighted (x, y) = Tuple (0.f, 0.f, 0.f);
    weighted (x, y) = Tuple (weighted (x, y)[0] + w * input (u, v, 1),
                             weighted (x, y)[1] + w * input (u, v, 2),
                             weighted (x, y)[2] + w);

    const Expr norm = weighted (x, y)[2];
    const Expr corrected
        = select (c == 1, weighted (x, y)[0], weighted (x, y)[1]) / norm;
    output (x, y, c)
        = select (c == 0 || c == 3 || norm == 0.f, input (x, y, c), corrected);

    dt::interleaved_rgba (input);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    Var xi, yi;
    estimate.compute_root ();
    line.compute_root ();
    carry.compute_root ();
    if (device_target.has_gpu_feature ())
      {
        estimate.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        line.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        line.update ()
            .reorder (columns, y)
            .gpu_tile (y, yi, 64, TailStrategy::GuardWithIf);
        carry.gpu_single_thread ();
        carry.update ().gpu_single_thread ();
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      {
        estimate.parallel (y);
        line.parallel (y);
        line.update ().reorder (columns, y).parallel (y);
        output.parallel (y);
      }
    local_sum.compute_at (estimate, device_target.has_gpu_feature () ? xi : x);
    weighted.compute_at (output, device_target.has_gpu_feature () ? xi : x);
  }
};
}

HALIDE_REGISTER_GENERATOR (Defringe, dt_defringe)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
