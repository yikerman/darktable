/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bilateral.h"
#include "lab_clusters.h"
#include "pointwise.h"

#include <type_traits>

namespace
{
using namespace Halide;

struct NoGrid {};

template<typename Grid>
class ColorMapping : public Generator<ColorMapping<Grid>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> histogram{ "histogram" }, clusters{ "clusters" };
  GeneratorInput<int> count{ "count" };
  GeneratorInput<float> equalization{ "equalization" };
  Grid grid;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Target device_target = this->get_target();
    const Expr L = input(x, y, 0), a = input(x, y, 1), b = input(x, y, 2);
    // encode the correction in the bilateral grid's lightness range
    const Expr matched = L * (1.f - equalization) + dt::lab_histogram(histogram, L) * equalization;
    Func delta;
    delta(x, y) = clamp(.5f * (matched - L) + 50.f, 0.f, 100.f);
    Expr correction = delta(x, y);
    if constexpr(std::is_same_v<Grid, dt::Bilateral>)
      correction = max(0.f, correction + grid.detail(device_target, input, delta, x, y));
    const Expr lightness = clamp(2.f * (correction - 50.f) + L, 0.f, 100.f);

    // in Shepard interpolation direct hits share the entire weight
    const dt::LabClusters colors(clusters, a, b);
    dt::LabClusters::Values weight;
    Expr direct = cast<bool>(false);
    for(int k = 0; k < dt::LabClusters::size; k++)
    {
      const Expr d2 = colors.distance[k];
      direct = direct || (k < count && d2 < 1.e-6f);
      weight[k] = select(k < count, 1.f / select(d2 > 1.e-6f, d2, -1.f), 0.f);
    }
    for(Expr &w : weight)
      w = select(direct, select(w < 0.f, 1.f, 0.f), w);
    const auto [mapped_a, mapped_b] = colors.map(weight);

    // keep black neutral so later luminance ratios cannot amplify residual chroma
    output(x, y, c) = mux(c, { lightness, select(lightness <= 0.f, 0.f, mapped_a),
                               select(lightness <= 0.f, 0.f, mapped_b), input(x, y, 3) });
    dt::schedule_rgba(device_target, input, output, x, y, c);
  }
};

using Pointwise = ColorMapping<NoGrid>;
using Smooth = ColorMapping<dt::Bilateral>;
}

HALIDE_REGISTER_GENERATOR(Pointwise, dt_colormapping)
HALIDE_REGISTER_GENERATOR(Smooth, dt_colormapping_smooth)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
