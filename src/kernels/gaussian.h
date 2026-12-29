/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "model_grid.h"

#include <initializer_list>

namespace dt
{
struct LabClamp
{
  Halide::Expr unbound;

  Halide::Expr
  operator() (Halide::Expr value, Halide::Expr c) const
  {
    using namespace Halide;
    const Expr low = select (c == 0 || c == 3, 0.f, -128.f);
    const Expr high = select (c == 0, 100.f, c == 3, 1.f, 128.f);
    return select (unbound != 0, value, clamp (value, low, high));
  }
};

struct Gaussian
{
  Halide::GeneratorInput<float[8]> coefficients;

  explicit Gaussian (const char *name = "gaussian") : coefficients (name) {}

  // the two recurrences traverse a column from opposite ends. Transposing
  // the result lets the second axis reuse the same scan
  template <typename Clamp>
  Halide::Func
  columns (const Halide::Target &target, Halide::Func src, Halide::Expr origin,
           Halide::Expr extent, const int channels, Clamp limit)
  {
    using namespace Halide;
    const Expr a0 = coefficients[0], a1 = coefficients[1],
               a2 = coefficients[2], a3 = coefficients[3];
    const Expr b1 = coefficients[4], b2 = coefficients[5],
               first = coefficients[6], last = coefficients[7];
    Var x, y, c;
    RDom seed (-2, 2), r (0, extent);
    const Expr end = origin + extent - 1;
    Func bounded, forward, backward, result;
    bounded (x, y, c) = limit (src (x, y, c), c);

    // disjoint channel ranges let compute_with assign the two directions
    // to different workgroups in one launch, keeping separate allocations
    const Expr reverse_channel = c - channels;
    forward (x, y, c) = undef<float> ();
    backward (x, y, c) = undef<float> ();
    forward (x, seed, c) = first * bounded (x, origin, c);
    backward (x, seed, c) = last * bounded (x, end, reverse_channel);
    // 1 + b1 + b2 = (1 - exp(-alpha))^2. write the recurrence as
    // increments so a flat line stays at its steady state even at large sigma
    const Expr decay = 1.f + .5f * b1;
    const auto step = [&] (Func scan, Expr a, Expr b, Expr dc, Expr p, Expr q)
      {
        const Expr previous = scan (x, r - 1, c), older = scan (x, r - 2, c);
        const Expr error = dc * (.5f * p + .5f * q) - previous;
        const Expr delta = .5f * (a - b) * (p - q) + decay * decay * error;
        return strict_float (previous + (b2 * (previous - older) + delta));
      };
    forward (x, r, c)
        = step (forward, a0, a1, first, bounded (x, origin + r, c),
                bounded (x, max (origin, origin + r - 1), c));
    backward (x, r, c)
        = step (backward, a2, a3, last,
                bounded (x, min (end, end - r + 1), reverse_channel),
                bounded (x, min (end, end - r + 2), reverse_channel));
    result (y, x, c)
        = forward (x, y - origin, c) + backward (x, end - y, c + channels);

    forward.bound (c, 0, channels);
    backward.bound (c, channels, channels);
    schedule_columns (target, result, { forward, backward }, channels, seed,
                      r);
    if (target.has_gpu_feature ())
      for (int i : { 0, 1 })
        backward.update (i).compute_with (forward.update (i), x);
    return result;
  }

  static void
  schedule_columns (const Halide::Target &target, Halide::Func result,
                    std::initializer_list<Halide::Func> scans, int channels,
                    Halide::RDom seed, Halide::RDom r)
  {
    using namespace Halide;
    const auto axes = result.args ();
    Var y = axes[0], x = axes[1], c = axes[2], xi;
    if (target.has_gpu_feature ())
      {
        for (Func scan : scans)
          {
            scan.compute_root ();
            scan.update (0)
                .split (x, x, xi, 128, TailStrategy::GuardWithIf)
                .reorder (seed, xi, x, c)
                .gpu_blocks (x, c)
                .gpu_threads (xi);
            scan.update (1)
                .split (x, x, xi, 128, TailStrategy::GuardWithIf)
                .reorder (r, xi, x, c)
                .gpu_blocks (x, c)
                .gpu_threads (xi);
          }
      }
    else
      {
        // independent columns share a vector. Only that strip needs both
        // directions
        const int lanes = target.natural_vector_size<float> ();
        result.compute_root ()
            .bound (c, 0, channels)
            .split (x, x, xi, lanes, TailStrategy::GuardWithIf)
            .reorder (c, y, xi, x)
            .unroll (c)
            .parallel (x);
        for (Func scan : scans)
          {
            scan.compute_at (result, x);
            scan.update (0)
                .reorder (c, x, seed)
                .unroll (c)
                .vectorize (x, lanes, TailStrategy::GuardWithIf);
            scan.update (1).reorder (c, x, r).unroll (c).vectorize (
                x, lanes, TailStrategy::GuardWithIf);
          }
      }
  }

  // the CPU scan already stores the sum of both directions. On the GPU
  // materialize it when another scan or several consumers will read it
  static void
  store_sum (const Halide::Target &target, Halide::Func sum,
             const int channels)
  {
    if (target.has_gpu_feature ())
      {
        const auto axes = sum.args ();
        schedule_channels (target, sum, axes[0], axes[1], axes[2], channels);
      }
  }

  template <typename Image, typename Clamp>
  Halide::Func
  blur (const Halide::Target &target, const Image &image, Halide::Func src,
        const int channels, Clamp limit)
  {
    // sum the opposing scans before starting the other axis so their two
    // planes can retire and the next scan reads contiguous columns
    Halide::Func vertical = columns (target, src, image.dim (1).min (),
                                     image.dim (1).extent (), channels, limit);
    store_sum (target, vertical, channels);
    return columns (target, vertical, image.dim (0).min (),
                    image.dim (0).extent (), channels, limit);
  }

  template <typename Image>
  Halide::Func
  blur (const Halide::Target &target, const Image &image, Halide::Func src,
        const int channels)
  {
    return blur (target, image, src, channels,
                 [] (Halide::Expr value, Halide::Expr) { return value; });
  }
};
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
