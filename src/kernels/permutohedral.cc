/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "rgb_norms.h"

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

  void
  generate ()
  {
    Var x, y, c;
    const Func src = BoundaryConditions::repeat_edge (input);
    RDom r (-radius, 2 * radius + 1, -radius, 2 * radius + 1);
    const Expr sx = x + r.x, sy = y + r.y;
    Expr distance = (r.x * r.x + r.y * r.y) / (2.f * sigma * sigma);
    for (int i = 0; i < 3; ++i)
      {
        const Expr delta = input (x, y, i) - src (sx, sy, i);
        distance += delta * delta / (2.f * range[i] * range[i]);
      }

    // the common spatial normalization cancels in the quotient
    const Expr w = exp (-distance);
    Func accum;
    accum (x, y) = Tuple (0.f, 0.f, 0.f, 0.f);
    accum (x, y)
        = Tuple (accum (x, y)[0] + w * src (sx, sy, 0),
                 accum (x, y)[1] + w * src (sx, sy, 1),
                 accum (x, y)[2] + w * src (sx, sy, 2), accum (x, y)[3] + w);
    const Expr interior = x >= input.dim (0).min () + radius
                          && x <= input.dim (0).max () - radius
                          && y >= input.dim (1).min () + radius
                          && y <= input.dim (1).max () - radius;
    const Expr value
        = mux (c, { accum (x, y)[0], accum (x, y)[1], accum (x, y)[2] });
    output (x, y, c)
        = select (interior && c < 3, value / accum (x, y)[3], input (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

// following Andrew Adams, Jongmin Baek and Abe Davis, Fast High-Dimensional
// Filtering Using the Permutohedral Lattice. See also iop/Permutohedral.h
template <int D> struct Project
{
  GeneratorOutput<Func> simplex{ "simplex", { Int (32), Float (32) }, 3 };

  void
  operator() (const Target &target, Var x, Var y, const std::array<Expr, D> &p)
  {
    Var k;
    constexpr int n = D + 1;
    float scale[D];
    for (int i = 0; i < D; ++i)
      scale[i]
          = (1.f / sqrtf ((i + 1.f) * (i + 2.f))) * (n * sqrtf (2.f / 3.f));
    Expr elevated[n], greedy[n], residual[n], rank[n];
    elevated[D] = -D * p[D - 1] * scale[D - 1];
    for (int i = D - 1; i > 0; --i)
      elevated[i] = elevated[i + 1] - i * p[i - 1] * scale[i - 1]
                    + (i + 2) * p[i] * scale[i];
    elevated[0] = elevated[1] + 2 * p[0] * scale[0];

    const Expr reciprocal = D == 5 ? Expr (1. / n) : Expr (1.f / n);
    Expr total = cast<int64_t> (0);
    for (int i = 0; i < n; ++i)
      {
        const Expr v = elevated[i] * reciprocal;
        const Expr lo = floor (v) * n, hi = ceil (v) * n;
        const Expr nearest
            = select (hi - elevated[i] < elevated[i] - lo, hi, lo);
        greedy[i] = cast<int> (nearest);
        total += greedy[i];
        residual[i] = elevated[i] - greedy[i];
        rank[i] = 0;
      }
    for (int i = 0; i < D; ++i)
      for (int j = i + 1; j < n; ++j)
        {
          const Expr below = residual[i] < residual[j];
          rank[i] += select (below, 1, 0);
          rank[j] += select (below, 0, 1);
        }

    // rotating ranks to bring the nearest vertex onto the zero-sum plane
    // also gives the order of the steps around the simplex
    Expr order = 0;
    for (int i = 0; i < n; ++i)
      {
        const Expr shifted = rank[i] + cast<int> (total / n);
        greedy[i] -= (shifted / n) * n;
        rank[i] = shifted % n;
        order += i << (3 * (D - rank[i]));
        residual[i] = (elevated[i] - greedy[i]) * reciprocal;
      }

    Expr sorted[n];
    for (int j = 0; j < n; ++j)
      {
        sorted[j] = 0.f;
        for (int i = 0; i < n; ++i)
          sorted[j] += select (rank[i] == D - j, residual[i],
                               cast (reciprocal.type (), 0));
      }
    std::vector<Expr> keys (greedy, greedy + D),
        weights{ sorted[0] + (1.f - sorted[D]) };
    keys.push_back (order);
    for (int j = 1; j < n; ++j)
      weights.push_back (sorted[j] - sorted[j - 1]);
    // the residual comparisons must agree for every coordinate and weight.
    // reassociation can break ties differently and disconnect the simplex
    simplex (k, x, y)
        = strict_float (Tuple (mux (k, keys), cast<float> (mux (k, weights))));

    const int lanes = target.natural_vector_size<float> ();
    simplex.bound (k, 0, n)
        .unroll (k)
        .vectorize (x, lanes, TailStrategy::GuardWithIf)
        .parallel (y);
  }
};

class BilateralProject : public Generator<BilateralProject>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> spatial{ "spatial" };
  Input<float[3]> range{ "range" };
  Project<5> project;

  void
  generate ()
  {
    Var x, y;
    dt::interleaved_rgba (input);
    // a key moves by less than 30 for each unit of a position, so its integers
    // and those of its neighbors do not overflow. colors beyond the limit
    // count as equal
    const auto color = [&] (int c)
      {
        constexpr double limit = INT32_MAX / 40;
        return clamp (cast<double> (input (x, y, c)) * range[c], Expr (-limit),
                      Expr (limit));
      };
    // absolute positions preserve the same lattice phase on every tile.
    // at small range sigmas, HDR colors can exceed 2^24 lattice units.
    // keep the fractional part until the simplex weights have been formed
    project (get_target (), x, y,
             { cast<double> (x) * spatial, cast<double> (y) * spatial,
               color (0), color (1), color (2) });
  }
};

template <int D, int Channels = D - 1>
class Splat : public Generator<Splat<D, Channels>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<int32_t, 3>> vertices{ "vertices" };
  GeneratorInput<Buffer<float, 3>> weights{ "weights" };
  GeneratorOutput<Buffer<float, 2>> values{ "values" };

  void
  generate ()
  {
    Var c, v;
    if constexpr (Channels == 4)
      dt::interleaved_rgba (input);
    RDom r (0, D + 1, input.dim (0).min (), input.dim (0).extent (),
            input.dim (1).min (), input.dim (1).extent ());
    const Expr index
        = clamp (vertices (r.x, r.y, r.z), 0, values.dim (1).extent () - 1);
    values (c, v) = 0.f;
    const Expr sample = input (r.y, r.z, Channels == 2 ? Expr (0) : Expr (c));
    values (c, index)
        += weights (r.x, r.y, r.z) * select (c == Channels - 1, 1.f, sample);
    values.bound (c, 0, Channels).vectorize (c);
    values.update ().reorder (c, r.x, r.y, r.z).vectorize (c);
  }
};

template <int Channels> class Blur : public Generator<Blur<Channels>>
{
public:
  GeneratorInput<Buffer<float, 2>> values{ "values" };
  GeneratorInput<Buffer<int32_t, 2>> neighbors{ "neighbors" };
  GeneratorOutput<Buffer<float, 2>> output{ "output" };

  void
  generate ()
  {
    Var c, v;
    const Func src = BoundaryConditions::constant_exterior (values, 0.f);
    output (c, v) = .25f * src (c, neighbors (0, v)) + .5f * values (c, v)
                    + .25f * src (c, neighbors (1, v));
    output.bound (c, 0, Channels).vectorize (c);
    if (this->get_target ().has_gpu_feature ())
      {
        Var vi;
        output.gpu_tile (v, vi, 128, TailStrategy::GuardWithIf);
      }
    else
      output.parallel (v, 256, TailStrategy::GuardWithIf);
  }
};

template <int D, int Channels = D - 1> struct Slice
{
  GeneratorInput<Buffer<float, 2>> values{ "values" };
  GeneratorInput<Buffer<int32_t, 3>> vertices{ "vertices" };
  GeneratorInput<Buffer<float, 3>> weights{ "weights" };

  Expr
  operator() (Expr x, Expr y, Expr c) const
  {
    Expr value = 0.f, mass = 0.f;
    for (int k = 0; k <= D; ++k)
      {
        const Expr v
            = clamp (vertices (k, x, y), 0, values.dim (1).extent () - 1);
        value += weights (k, x, y) * values (c, v);
        mass += weights (k, x, y) * values (Channels - 1, v);
      }
    return value / mass;
  }
};

class BilateralSlice : public Generator<BilateralSlice>
{
public:
  Slice<5> base;
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = select (c == 3, input (x, y, 3), base (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

template <int D> class MaskProject : public Generator<MaskProject<D>>
{
public:
  GeneratorInput<Buffer<uint8_t, 3>> guide{ "guide" };
  GeneratorInput<float> color{ "color" };
  Project<D> project;

  void
  generate ()
  {
    Var x, y;
    dt::interleaved_rgba (guide);
    std::array<Expr, D> p;
    p[0] = (x - guide.dim (0).min ()) * .2f;
    p[1] = (y - guide.dim (1).min ()) * .2f;
    if constexpr (D == 5)
      for (int c = 0; c < 3; ++c)
        p[2 + c] = guide (x, y, c) * color;
    project (this->get_target (), x, y, p);
  }
};

template <int D> class MaskSlice : public Generator<MaskSlice<D>>
{
public:
  Slice<D, 2> base;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = base (x, y, 0);
    output.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

class Posterior : public Generator<Posterior>
{
public:
  Input<Buffer<float, 3>> prior{ "prior" }, spatial{ "spatial" },
      bilateral{ "bilateral" };
  Input<float> weight{ "weight" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr p = clamp (prior (x, y, c), 1.e-6f, 1.f - 1.e-6f);
    const Expr energy = log (p / (1.f - p))
                        + 3.f * (2.f * spatial (x, y, c) - 1.f)
                        + weight * (2.f * bilateral (x, y, c) - 1.f);
    output (x, y, c) = 1.f / (1.f + exp (-energy));
    output.parallel (y).vectorize (x, 8, TailStrategy::GuardWithIf);
  }
};

using SpatialSplat = Splat<2, 2>;
using ColorSplat = Splat<5, 2>;
}

HALIDE_REGISTER_GENERATOR (MaskProject<2>, dt_object_spatial)
HALIDE_REGISTER_GENERATOR (MaskProject<5>, dt_object_bilateral)
HALIDE_REGISTER_GENERATOR (SpatialSplat, dt_object_spatial_splat)
HALIDE_REGISTER_GENERATOR (ColorSplat, dt_object_bilateral_splat)
HALIDE_REGISTER_GENERATOR (Blur<2>, dt_object_blur)
HALIDE_REGISTER_GENERATOR (MaskSlice<2>, dt_object_spatial_slice)
HALIDE_REGISTER_GENERATOR (MaskSlice<5>, dt_object_bilateral_slice)
HALIDE_REGISTER_GENERATOR (Posterior, dt_object_posterior)
HALIDE_REGISTER_GENERATOR (BilateralDirect, dt_bilateral_direct)
HALIDE_REGISTER_GENERATOR (BilateralProject, dt_permutohedral_project)
HALIDE_REGISTER_GENERATOR (Splat<5>, dt_permutohedral_splat)
HALIDE_REGISTER_GENERATOR (Blur<4>, dt_permutohedral_blur)
HALIDE_REGISTER_GENERATOR (BilateralSlice, dt_permutohedral_slice)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
