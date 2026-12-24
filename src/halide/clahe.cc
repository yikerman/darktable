/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

constexpr int last_bin = 256;
constexpr int bins = last_bin + 1;

// the legacy remainder is spread at a fixed stride, including bin zero
Expr _share(Expr amount, Expr bin)
{
  const Expr extra = amount % bins;
  const Expr step = last_bin / max(extra, 1);
  return amount / bins + select(extra != 0 && bin % step == 0, 1, 0);
}

class Clahe : public Generator<Clahe>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> radius{ "radius" };
  Input<float> slope{ "slope" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, b, c;
    const dt::RGB src = { input(x, y, 0), input(x, y, 1), input(x, y, 2) };
    const Expr high = clamp(max(src[0], src[1], src[2]), 0.f, 1.f);
    const Expr low = clamp(min(src[0], src[1], src[2]), 0.f, 1.f);
    Func bin("bin");
    bin(x, y) = cast<int>((high + low) * (last_bin / 2.f) + .5f);

    const Expr left = max(x - radius, input.dim(0).min());
    const Expr right = min(x + radius, input.dim(0).max());
    const Expr top = max(y - radius, input.dim(1).min());
    const Expr bottom = min(y + radius, input.dim(1).max());
    const auto clip_limit = [&](Expr area) { return cast<int>(slope * area / last_bin + .5f); };
    const Expr limit = clip_limit((right - left + 1) * (bottom - top + 1));

    // the final bin carries the excess of the last two histogram sweeps
    Func hist("hist");
    hist(x, y, b) = Tuple(0, 0, -1);
    RDom r(input.dim(0).min(), input.dim(0).extent(), input.dim(1).min(), input.dim(1).extent());
    r.where(r.x >= left && r.x <= right && r.y >= top && r.y <= bottom);
    hist(x, y, clamp(bin(r.x, r.y), 0, last_bin))[0] += 1;

    // each changing sweep increases the capped count or the total count.
    // capped counts sum to at most bins * limit, and the excess can grow
    // only to its next multiple of bins
    const Expr diameter = 2 * radius + 1;
    const Expr area = min(input.dim(0).extent(), diameter) * min(input.dim(1).extent(), diameter);
    RDom pass(0, bins, 0, bins, 0, 2 * clip_limit(area) + 2);
    const Expr excess = hist(x, y, last_bin)[1];
    const Expr active = select(excess != hist(x, y, last_bin)[2], bins, 0);
    pass.where(pass.x < active && pass.y < active);
    const Expr value = hist(x, y, pass.x)[0] + _share(excess, pass.x);
    const Expr carried = select(pass.x == 0, 0, hist(x, y, max(pass.x - 1, 0))[1]);
    hist(x, y, pass.x) = Tuple(min(value, limit), carried + max(0, value - limit), excess);

    RDom i(0, bins);
    Func cdf("cdf");
    const Expr count = hist(x, y, i)[0] + _share(excess, i);
    cdf(x, y) = Tuple(0, 0, 0);
    cdf(x, y) = Tuple(cdf(x, y)[0] + select(i <= bin(x, y), count, 0),
                      cdf(x, y)[1] + count,
                      select(cdf(x, y)[2] == 0, count, cdf(x, y)[2]));
    const Expr light = (cdf(x, y)[0] - cdf(x, y)[2]) / cast<float>(cdf(x, y)[1] - cdf(x, y)[2]);
    const dt::RGB hsl = dt::rgb_to_hsl(src);
    const dt::RGB rgb = dt::hsl_to_rgb(hsl[0], hsl[1], light);
    output(x, y, c) = mux(c, { rgb[0], rgb[1], rgb[2], 0.f });

    dt::interleaved_rgba(input);
    dt::interleaved_rgba(output);
    output.bound(c, 0, 4).reorder(c, x, y).unroll(c);
    bin.compute_root();
    Var pixel = x;
    if(get_target().has_gpu_feature())
    {
      Var xi, yi;
      bin.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      pixel = xi;
    }
    else
    {
      bin.vectorize(x, get_target().natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
      output.parallel(y);
    }
    hist.compute_at(output, pixel);
    cdf.compute_at(output, pixel);
  }
};
}

HALIDE_REGISTER_GENERATOR(Clahe, dt_clahe)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
