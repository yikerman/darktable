/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bilateral.h"
#include "color.h"
#include "pointwise.h"

#include <array>
#include <limits>
#include <type_traits>

namespace
{
using namespace Halide;
constexpr int bins = 2048, limit = 5;

Expr
_bin (Expr l)
{
  return cast<int> (clamp (l * bins / 100.f, 0.f, float (bins - 1)));
}

// at most 64 partial histograms, including on very tall frames
void
_reduce (Func result, RDom r)
{
  Var stripe;
  RVar yo, yi;
  Func partial = result.update ()
                     .split (r.y, yo, yi, max (64, (r.y.extent () + 63) / 64),
                             TailStrategy::GuardWithIf)
                     .rfactor (yo, stripe);
  partial.compute_root ().parallel (stripe);
  partial.update ().parallel (stripe);
}

class Distribution : public Generator<Distribution>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 1>> cdf{ "cdf" }, extremes{ "extremes" };

  void
  generate ()
  {
    Var i;
    dt::interleaved_rgba (input);
    RDom r (input.dim (0).min (), input.dim (0).extent (),
            input.dim (1).min (), input.dim (1).extent ());
    Func counts, scan;
    counts (i) = 0;
    counts (_bin (input (r.x, r.y, 0))) += 1;
    scan (i) = counts (i);
    RDom k (1, bins - 1);
    scan (k) += scan (k - 1);
    cdf (i) = floor (
        min (float (bins - 1), scan (i) * (float (bins) / scan (bins - 1))));
    cdf.dim (0).set_bounds (0, bins);

    Func bounds;
    const Expr value = input (r.x, r.y, 1 + i / 2);
    bounds (i) = -std::numeric_limits<float>::max ();
    bounds (i) = max (bounds (i), select (i % 2 == 0, -value, value));
    extremes (i) = bounds (i);
    extremes.dim (0).set_bounds (0, 4);

    counts.compute_root ();
    _reduce (counts, r);
    scan.compute_root ();
    bounds.compute_root ().bound (i, 0, 4).unroll (i);
    bounds.update ().reorder (i, r.x, r.y).unroll (i);
    _reduce (bounds, r);
  }
};

class Iteration : public Generator<Iteration>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 2>> centers{ "centers" };
  Input<int> count{ "count" };
  Output<Buffer<float, 2>> output{ "output" };

  void
  generate ()
  {
    dt::interleaved_rgba (input);
    Var k, c;
    RDom r (input.dim (0).min (), input.dim (0).extent (),
            input.dim (1).min (), input.dim (1).extent ());
    const Expr a = input (r.x, r.y, 1), b = input (r.x, r.y, 2);
    Expr closest = 0, best = std::numeric_limits<float>::max ();
    for (int j = 0; j < limit; j++)
      {
        const Expr u = a - centers (0, j), v = b - centers (1, j),
                   d = u * u + v * v;
        closest = select (j < count && d < best, j, closest);
        best = min (best, d);
      }

    // centered moments keep a flat channel's variance zero after convergence
    const Expr da = cast<double> (a) - centers (0, closest);
    const Expr db = cast<double> (b) - centers (1, closest);
    Func sums;
    const Expr zero = cast<double> (0);
    sums (k) = Tuple (0, zero, zero, zero, zero);
    const auto at = sums (closest);
    sums (closest) = Tuple (at[0] + 1, at[1] + da, at[2] + db, at[3] + da * da,
                            at[4] + db * db);

    const auto t = sums (k);
    const Expr n = max (t[0], 1);
    const Expr u = t[1] / n, v = t[2] / n;
    const Expr area = input.dim (0).extent () * input.dim (1).extent ();
    output (c, k)
        = mux (c, { cast<float> (centers (0, k) + u),
                    cast<float> (centers (1, k) + v),
                    cast<float> (sqrt (max (zero, t[3] / n - u * u))),
                    cast<float> (sqrt (max (zero, t[4] / n - v * v))),
                    cast<float> (t[0]) / area });
    centers.dim (0).set_bounds (0, 5);
    centers.dim (1).set_bounds (0, limit);
    output.dim (0).set_bounds (0, 5);
    output.dim (1).set_bounds (0, limit);
    sums.compute_root ();
    _reduce (sums, r);
    output.bound (c, 0, 5).unroll (c);
  }
};

struct NoGrid
{
};
template <class Grid> class ColorMapping : public Generator<ColorMapping<Grid>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> histogram{ "histogram" };
  GeneratorInput<Buffer<float, 2>> clusters{ "clusters" };
  GeneratorInput<int> count{ "count" };
  GeneratorInput<float> equalization{ "equalization" };
  Grid grid;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Target target = this->get_target ();
    const Expr L = input (x, y, 0), a = input (x, y, 1), b = input (x, y, 2);
    histogram.dim (0).set_bounds (0, bins);
    clusters.dim (0).set_bounds (0, 6);
    clusters.dim (1).set_bounds (0, limit);
    const Expr matched
        = L * (1.f - equalization) + histogram (_bin (L)) * equalization;
    Func delta;
    delta (x, y) = clamp (.5f * (matched - L) + 50.f, 0.f, 100.f);
    Expr correction = delta (x, y);
    if constexpr (std::is_same_v<Grid, dt::Bilateral>)
      correction
          = max (0.f, correction + grid.detail (target, input, delta, x, y));
    const Expr lightness = clamp (2.f * (correction - 50.f) + L, 0.f, 100.f);

    // direct hits share all the weight in Shepard interpolation
    std::array<Expr, limit> weight, mapped_a, mapped_b;
    Expr direct = cast<bool> (false);
    for (int k = 0; k < limit; k++)
      {
        const Expr da = a - clusters (0, k), db = b - clusters (1, k);
        const Expr d2 = da * da + db * db;
        direct = direct || (k < count && d2 < 1.e-6f);
        weight[k]
            = select (k < count, 1.f / select (d2 > 1.e-6f, d2, -1.f), 0.f);
        mapped_a[k] = da * clusters (2, k) + clusters (4, k);
        mapped_b[k] = db * clusters (3, k) + clusters (5, k);
      }
    Expr sum = 0.f, u = 0.f, v = 0.f;
    for (auto &w : weight)
      {
        w = select (direct, select (w < 0.f, 1.f, 0.f), w);
        sum += w;
      }
    for (int k = 0; k < limit; k++)
      {
        const Expr w = weight[k] / select (sum > 0.f, sum, 1.f);
        u += w * mapped_a[k];
        v += w * mapped_b[k];
      }
    output (x, y, c)
        = mux (c, { lightness, select (lightness <= 0.f, 0.f, u),
                    select (lightness <= 0.f, 0.f, v), input (x, y, 3) });
    dt::schedule_rgba (target, input, output, x, y, c);
  }
};
using Pointwise = ColorMapping<NoGrid>;
using Smooth = ColorMapping<dt::Bilateral>;

class Swatches : public Generator<Swatches>
{
public:
  Input<float> a{ "a" }, b{ "b" }, sigma_a{ "sigma_a" }, sigma_b{ "sigma_b" };
  Input<float[9]> matrix{ "matrix" };
  Output<Buffer<float, 3>> output{ "output" };
  void
  generate ()
  {
    Var x, y, c;
    const auto rgb = dt::transform (
        matrix, dt::lab_to_xyz ({ 53.390011f, a + (x - 1) * sigma_a,
                                  b + (y - 1) * sigma_b }));
    output (c, x, y) = dt::encode_srgb (mux (c, { rgb[0], rgb[1], rgb[2] }));
    output.bound (c, 0, 3).unroll (c);
  }
};
}
HALIDE_REGISTER_GENERATOR (Distribution, dt_mapping_distribution)
HALIDE_REGISTER_GENERATOR (Iteration, dt_mapping_iteration)
HALIDE_REGISTER_GENERATOR (Pointwise, dt_colormapping)
HALIDE_REGISTER_GENERATOR (Smooth, dt_colormapping_smooth)
HALIDE_REGISTER_GENERATOR (Swatches, dt_mapping_swatches)
