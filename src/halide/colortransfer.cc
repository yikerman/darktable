/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "lab_clusters.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class ColorTransfer : public Generator<ColorTransfer>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> histogram{ "histogram" }, clusters{ "clusters" };
  Input<int> count{ "count" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr L = clamp(dt::lab_histogram(histogram, input(x, y, 0)), 0.f, 100.f);
    const dt::LabClusters colors(clusters, input(x, y, 1), input(x, y, 2));
    Expr low = colors.distance[0], high = low;
    for(int k = 1; k < dt::LabClusters::size; k++)
    {
      low = select(k < count, min(low, colors.distance[k]), low);
      high = select(k < count, max(high, colors.distance[k]), high);
    }
    // the distance range cancels in normalization. Equal distances keep their original weights
    const Expr origin = select(high > low, low, 0.f);
    dt::LabClusters::Values weight;
    for(int k = 0; k < dt::LabClusters::size; k++)
      weight[k] = select(k < count, colors.distance[k] - origin, 0.f);

    const auto [a, b] = colors.map(weight);
    output(x, y, c) = mux(c, { L, a, b, input(x, y, 3) });
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ColorTransfer, dt_colortransfer)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
