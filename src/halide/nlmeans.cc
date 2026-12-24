/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "denoise.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Nlmeans : public Generator<Nlmeans>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> offsets{ "offsets" };
  Input<int> radius{ "radius" };
  Input<float> norm_l{ "norm_l" }, norm_c{ "norm_c" }, luma{ "luma" }, chroma{ "chroma" };
  Input<float> sharpness{ "sharpness" }, center{ "center" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c, q;
    offsets.dim(0).set_min(0);
    // mirror_interior needs a nonzero period, even for a one-pixel axis
    const Func src = BoundaryConditions::mirror_interior(BoundaryConditions::repeat_edge(input),
      { { input.dim(0).min(), max(2, input.dim(0).extent()) },
        { input.dim(1).min(), max(2, input.dim(1).extent()) } });
    Func sample, distance, vertical, weight, accum;
    sample(x, y, q, c) = src(x + cast<int>(offsets(2*q)), y + cast<int>(offsets(2*q+1)), c);
    Expr delta = 0.f;
    for(int i = 0; i < 3; ++i)
    {
      const Expr diff = sample(x, y, q, i) - src(x, y, i);
      delta += diff * diff * (i ? norm_c : norm_l);
    }
    distance(x, y, q) = delta;
    const Expr side = 2 * radius + 1;
    RDom r(-radius, side);
    vertical(x, y, q) = sum(distance(x, y + r, q));
    const Expr patch = sum(vertical(x + r, y, q));
    const Expr extra = max(0.f, center);
    const Expr biased = (patch + extra * side * side * distance(x, y, q)) / (1.f + extra);
    const Expr correction = select(center < 0.f, 0.f, 2.f);
    weight(x, y, q) = dt::denoise_weight(max(0.f, biased * sharpness - correction));

    RDom p(0, offsets.dim(0).extent() / 2);
    accum(x, y) = Tuple(0.f, 0.f, 0.f, 0.f);
    const Expr w = weight(x, y, p);
    accum(x, y) = Tuple(accum(x, y)[0] + w * sample(x, y, p, 0),
                        accum(x, y)[1] + w * sample(x, y, p, 1),
                        accum(x, y)[2] + w * sample(x, y, p, 2),
                        accum(x, y)[3] + w);

    const Expr denoised = mux(c, { accum(x, y)[0], accum(x, y)[1], accum(x, y)[2] }) / accum(x, y)[3];
    const Expr mix = select(c == 0, luma, chroma);
    output(x, y, c) = select(c == 3, input(x, y, c), lerp(input(x, y, c), denoised, mix));

    const Target device_target = get_target();
    dt::interleaved_rgba(input);
    dt::interleaved_rgba(output);
    output.bound(c, 0, 4).reorder(c, x, y).unroll(c);
    Var xi, yi;
    accum.compute_at(output, x);
    distance.compute_at(accum, p);
    vertical.compute_at(accum, p);
    if(device_target.has_gpu_feature())
    {
      output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      accum.bound_extent(x, 16).bound_extent(y, 16).gpu_threads(x, y);
      accum.update().reorder(x, y, p).gpu_threads(x, y);
      for(Func f : { distance, vertical })
        f.tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf).gpu_threads(xi, yi);
    }
    else
    {
      const int lanes = device_target.natural_vector_size<float>();
      output.tile(x, y, xi, yi, 64, 32, TailStrategy::GuardWithIf).parallel(y).vectorize(xi, lanes);
      accum.vectorize(x, lanes, TailStrategy::GuardWithIf);
      accum.update().reorder(x, y, p).vectorize(x, lanes, TailStrategy::GuardWithIf);
      distance.vectorize(x, lanes, TailStrategy::GuardWithIf);
      vertical.vectorize(x, lanes, TailStrategy::GuardWithIf);
    }
  }
};
}

HALIDE_REGISTER_GENERATOR(Nlmeans, dt_nlmeans)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
