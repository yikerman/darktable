/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

#include <cmath>

namespace
{
using namespace Halide;

class BilateralDirect : public Generator<BilateralDirect>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> radius{ "radius" };
  Input<float> sigma{ "sigma" };
  Input<float[3]> range{ "range" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Func src = BoundaryConditions::repeat_edge(input);
    RDom r(-radius, 2 * radius + 1, -radius, 2 * radius + 1);
    const Expr sx = x + r.x, sy = y + r.y;
    Expr distance = (r.x * r.x + r.y * r.y) / (2.f * sigma * sigma);
    for(int i = 0; i < 3; ++i)
    {
      const Expr delta = input(x, y, i) - src(sx, sy, i);
      distance += delta * delta / (2.f * range[i] * range[i]);
    }

    // the common spatial normalization cancels in the quotient
    const Expr w = exp(-distance);
    Func accum;
    accum(x, y) = Tuple(0.f, 0.f, 0.f, 0.f, 0.f);
    accum(x, y) = Tuple(accum(x, y)[0] + w * src(sx, sy, 0),
                        accum(x, y)[1] + w * src(sx, sy, 1),
                        accum(x, y)[2] + w * src(sx, sy, 2),
                        accum(x, y)[3] + w * src(sx, sy, 3),
                        accum(x, y)[4] + w);
    const Expr interior = x >= input.dim(0).min() + radius && x <= input.dim(0).max() - radius
                       && y >= input.dim(1).min() + radius && y <= input.dim(1).max() - radius;
    const Expr value = mux(c, { accum(x, y)[0], accum(x, y)[1], accum(x, y)[2], accum(x, y)[3] });
    output(x, y, c) = select(interior, value / accum(x, y)[4], input(x, y, c));
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

// following Andrew Adams, Jongmin Baek and Abe Davis, Fast High-Dimensional Filtering
// Using the Permutohedral Lattice. See also iop/Permutohedral.h
class Project : public Generator<Project>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> spatial{ "spatial" };
  Input<float[3]> range{ "range" };
  Output<Func> simplex{ "simplex", { Int(32), Float(32) }, 3 };

  void generate()
  {
    Var x, y, k;
    dt::interleaved_rgba(input);
    // the lattice phase is fixed to the image, including for a tile or viewport
    const Expr p[] = { x * spatial, y * spatial, input(x, y, 0) * range[0],
                       input(x, y, 1) * range[1], input(x, y, 2) * range[2] };
    float scale[5];
    for(int i = 0; i < 5; ++i)
      scale[i] = (1.f / sqrtf((i + 1.f) * (i + 2.f))) * (6.f * sqrtf(2.f / 3.f));
    Expr elevated[6], greedy[6], residual[6], rank[6];
    elevated[5] = -5 * p[4] * scale[4];
    for(int i = 4; i > 0; --i)
      elevated[i] = elevated[i + 1] - i * p[i - 1] * scale[i - 1] + (i + 2) * p[i] * scale[i];
    elevated[0] = elevated[1] + 2 * p[0] * scale[0];

    Expr total = 0;
    for(int i = 0; i < 6; ++i)
    {
      const Expr v = elevated[i] * (1.f / 6.f);
      const Expr lo = floor(v) * 6.f, hi = ceil(v) * 6.f;
      greedy[i] = cast<int>(select(hi - elevated[i] < elevated[i] - lo, hi, lo));
      total += greedy[i];
      residual[i] = elevated[i] - greedy[i];
      rank[i] = 0;
    }
    for(int i = 0; i < 5; ++i)
      for(int j = i + 1; j < 6; ++j)
      {
        const Expr below = residual[i] < residual[j];
        rank[i] += select(below, 1, 0);
        rank[j] += select(below, 0, 1);
      }

    // rotating ranks to bring the nearest vertex onto the zero-sum plane
    // also gives the order of the five steps around the simplex
    Expr order = 0;
    for(int i = 0; i < 6; ++i)
    {
      const Expr shifted = rank[i] + total / 6;
      greedy[i] -= (shifted / 6) * 6;
      rank[i] = shifted % 6;
      order += i << (3 * (5 - rank[i]));
      residual[i] = (elevated[i] - greedy[i]) * (1.f / 6.f);
    }

    Expr sorted[6];
    for(int j = 0; j < 6; ++j)
    {
      sorted[j] = 0.f;
      for(int i = 0; i < 6; ++i)
        sorted[j] += select(rank[i] == 5 - j, residual[i], 0.f);
    }
    const Expr key = mux(k, { greedy[0], greedy[1], greedy[2], greedy[3], greedy[4], order });
    const Expr weight = mux(k, { sorted[0] + (1.f - sorted[5]), sorted[1] - sorted[0],
                                 sorted[2] - sorted[1], sorted[3] - sorted[2],
                                 sorted[4] - sorted[3], sorted[5] - sorted[4] });
    // the residual comparisons must agree for every coordinate and weight.
    // reassociation can break ties differently and disconnect the simplex
    simplex(k, x, y) = strict_float(Tuple(key, weight));

    const int lanes = get_target().natural_vector_size<float>();
    simplex.bound(k, 0, 6).unroll(k).vectorize(x, lanes, TailStrategy::GuardWithIf).parallel(y);
  }
};

class Splat : public Generator<Splat>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<int32_t, 3>> vertices{ "vertices" };
  Input<Buffer<float, 3>> weights{ "weights" };
  Output<Buffer<float, 2>> values{ "values" };

  void generate()
  {
    Var c, v;
    dt::interleaved_rgba(input);
    RDom r(0, 6, input.dim(0).min(), input.dim(0).extent(), input.dim(1).min(), input.dim(1).extent());
    const Expr index = clamp(vertices(r.x, r.y, r.z), 0, values.dim(1).extent() - 1);
    values(c, v) = 0.f;
    values(c, index) += weights(r.x, r.y, r.z) * select(c == 3, 1.f, input(r.y, r.z, c));
    values.bound(c, 0, 4).vectorize(c);
    values.update().reorder(c, r.x, r.y, r.z).vectorize(c);
  }
};

class Blur : public Generator<Blur>
{
public:
  Input<Buffer<float, 2>> values{ "values" };
  Input<Buffer<int32_t, 2>> neighbors{ "neighbors" };
  Output<Buffer<float, 2>> output{ "output" };

  void generate()
  {
    Var c, v;
    const Func src = BoundaryConditions::constant_exterior(values, 0.f);
    output(c, v) = .25f * src(c, neighbors(0, v)) + .5f * values(c, v) + .25f * src(c, neighbors(1, v));
    output.bound(c, 0, 4).vectorize(c).parallel(v, 256, TailStrategy::GuardWithIf);
  }
};

class Slice : public Generator<Slice>
{
public:
  Input<Buffer<float, 2>> values{ "values" };
  Input<Buffer<int32_t, 3>> vertices{ "vertices" };
  Input<Buffer<float, 3>> weights{ "weights" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    Expr value = 0.f, mass = 0.f;
    for(int k = 0; k < 6; ++k)
    {
      const Expr v = clamp(vertices(k, x, y), 0, values.dim(1).extent() - 1);
      value += weights(k, x, y) * values(c, v);
      mass += weights(k, x, y) * values(3, v);
    }
    output(x, y, c) = select(c == 3, 1.f, value / mass);
    dt::interleaved_rgba(output);
    output.bound(c, 0, 4).reorder(c, x, y).vectorize(c).parallel(y);
  }
};
}

HALIDE_REGISTER_GENERATOR(BilateralDirect, dt_bilateral_direct)
HALIDE_REGISTER_GENERATOR(Project, dt_permutohedral_project)
HALIDE_REGISTER_GENERATOR(Splat, dt_permutohedral_splat)
HALIDE_REGISTER_GENERATOR(Blur, dt_permutohedral_blur)
HALIDE_REGISTER_GENERATOR(Slice, dt_permutohedral_slice)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
