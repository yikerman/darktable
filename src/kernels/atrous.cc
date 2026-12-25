/*
    This file is part of darktable,
    Copyright (C) 2017-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bspline.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Atrous : public Generator<Atrous>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, accumulated{ "accumulated" };
  Input<int> step{ "step" };
  Input<float> sharp{ "sharp" };
  Input<float[2]> threshold{ "threshold" }, boost{ "boost" };
  Output<Buffer<float, 3>> coarse{ "coarse" }, output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func src = BoundaryConditions::repeat_edge (input);
    Expr sum[] = { 0.f, 0.f, 0.f, 0.f };
    Expr norm[] = { 0.f, 0.f };
    for (int j = -2; j <= 2; ++j)
      for (int i = -2; i <= 2; ++i)
        {
          const Expr u = x + i * step, v = y + j * step;
          const Expr dl = input (x, y, 0) - src (u, v, 0);
          const Expr da = input (x, y, 1) - src (u, v, 1);
          const Expr db = input (x, y, 2) - src (u, v, 2);
          const float spatial
              = dt::binomial5_taps[i + 2] * dt::binomial5_taps[j + 2];
          const Expr wl = spatial * exp (-sharp * dl * dl);
          const Expr wc = spatial * exp (-sharp * (da * da + db * db));
          norm[0] += wl;
          norm[1] += wc;
          sum[0] += wl * src (u, v, 0);
          sum[1] += wc * src (u, v, 1);
          sum[2] += wc * src (u, v, 2);
          sum[3] += spatial * src (u, v, 3);
        }
    // the fourth channel has only spatial weights, but follows the lightness
    // controls
    coarse (x, y, c) = mux (
        c, { sum[0] / norm[0], sum[1] / norm[1], sum[2] / norm[1], sum[3] });
    const Expr chroma = c == 1 || c == 2;
    const Expr limit = select (chroma, threshold[1], threshold[0]);
    const Expr gain = select (chroma, boost[1], boost[0]);
    const Expr detail = input (x, y, c) - coarse (x, y, c);
    const Expr adjusted
        = gain * (max (detail - limit, 0.f) + min (detail + limit, 0.f));
    // the original is the coarsest residue plus all details. Replace each
    // detail once
    output (x, y, c) = accumulated (x, y, c) + (adjusted - detail);

    dt::schedule_weighted_wavelet (get_target (), input, coarse, x, y, c);
    dt::schedule_rgba (get_target (), accumulated, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Atrous, dt_atrous)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
