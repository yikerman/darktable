/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    Variable number of gradients interpolation adapted from dcraw 9.20.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
using Pixel = std::array<Expr, 4>;

struct Term
{
  int y1, x1, y2, x2, weight, directions;
};

// each bit selects a gradient, clockwise from northwest
constexpr Term terms[] = {
  { -2, -2, 0, -1, 1, 0x01 }, { -2, -2, 0, 0, 2, 0x01 },
  { -2, -1, -1, 0, 1, 0x01 }, { -2, -1, 0, -1, 1, 0x02 },
  { -2, -1, 0, 0, 1, 0x03 },  { -2, -1, 0, 1, 2, 0x01 },
  { -2, 0, 0, -1, 1, 0x06 },  { -2, 0, 0, 0, 2, 0x02 },
  { -2, 0, 0, 1, 1, 0x03 },   { -2, 1, -1, 0, 1, 0x04 },
  { -2, 1, 0, -1, 2, 0x04 },  { -2, 1, 0, 0, 1, 0x06 },
  { -2, 1, 0, 1, 1, 0x02 },   { -2, 2, 0, 0, 2, 0x04 },
  { -2, 2, 0, 1, 1, 0x04 },   { -1, -2, -1, 0, 1, 0x80 },
  { -1, -2, 0, -1, 1, 0x01 }, { -1, -2, 1, -1, 1, 0x01 },
  { -1, -2, 1, 0, 2, 0x01 },  { -1, -1, -1, 1, 1, 0x88 },
  { -1, -1, 1, -2, 1, 0x40 }, { -1, -1, 1, -1, 1, 0x22 },
  { -1, -1, 1, 0, 1, 0x33 },  { -1, -1, 1, 1, 2, 0x11 },
  { -1, 0, -1, 2, 1, 0x08 },  { -1, 0, 0, -1, 1, 0x44 },
  { -1, 0, 0, 1, 1, 0x11 },   { -1, 0, 1, -2, 2, 0x40 },
  { -1, 0, 1, -1, 1, 0x66 },  { -1, 0, 1, 0, 2, 0x22 },
  { -1, 0, 1, 1, 1, 0x33 },   { -1, 0, 1, 2, 2, 0x10 },
  { -1, 1, 1, -1, 2, 0x44 },  { -1, 1, 1, 0, 1, 0x66 },
  { -1, 1, 1, 1, 1, 0x22 },   { -1, 1, 1, 2, 1, 0x10 },
  { -1, 2, 0, 1, 1, 0x04 },   { -1, 2, 1, 0, 2, 0x04 },
  { -1, 2, 1, 1, 1, 0x04 },   { 0, -2, 0, 0, 2, 0x80 },
  { 0, -1, 0, 1, 2, 0x88 },   { 0, -1, 1, -2, 1, 0x40 },
  { 0, -1, 1, 0, 1, 0x11 },   { 0, -1, 2, -2, 1, 0x40 },
  { 0, -1, 2, -1, 1, 0x20 },  { 0, -1, 2, 0, 1, 0x30 },
  { 0, -1, 2, 1, 2, 0x10 },   { 0, 0, 0, 2, 2, 0x08 },
  { 0, 0, 2, -2, 2, 0x40 },   { 0, 0, 2, -1, 1, 0x60 },
  { 0, 0, 2, 0, 2, 0x20 },    { 0, 0, 2, 1, 1, 0x30 },
  { 0, 0, 2, 2, 2, 0x10 },    { 0, 1, 1, 0, 1, 0x44 },
  { 0, 1, 1, 2, 1, 0x10 },    { 0, 1, 2, -1, 2, 0x40 },
  { 0, 1, 2, 0, 1, 0x60 },    { 0, 1, 2, 1, 1, 0x20 },
  { 0, 1, 2, 2, 1, 0x10 },    { 1, -2, 1, 0, 1, 0x80 },
  { 1, -1, 1, 1, 1, 0x88 },   { 1, 0, 1, 2, 1, 0x08 },
  { 1, 0, 2, -1, 1, 0x40 },   { 1, 0, 2, 1, 1, 0x10 },
};

struct Mosaic
{
  Var x, y, c;
  Func raw, color, edge, linear;
  Expr xtrans;

  Mosaic (GeneratorInput<Buffer<float, 3>> &input, const dt::Sensor &sensor,
          Expr four)
  {
    xtrans = sensor.filters == 9;
    const Func src = BoundaryConditions::repeat_edge (input);
    raw (x, y) = max (0.f, src (x, y, 0));
    const Expr site = sensor.color (x, y);
    // VNG4 separates the two Bayer greens until the final average
    color (x, y)
        = select (!xtrans && four == 0 && site == 1 && (y & 1) == 0, 3, site);
    edge (x, y) = min (x - input.dim (0).min (), input.dim (0).max () - x,
                       y - input.dim (1).min (), input.dim (1).max () - y);
    linear (x, y, c) = dt::vng_linear (raw, color, edge, x, y, c);
    input.dim (2).set_bounds (0, 1).set_stride (1);
  }

  Pixel
  refine () const
  {
    std::array<Expr, 8> gradient;
    gradient.fill (0.f);
    for (const auto &t : terms)
      {
        // both ends of an accepted pair are measured, so no interpolated
        // channel is needed
        const Expr first = color (x + t.x1, y + t.y1);
        Expr accept = first == color (x + t.x2, y + t.y2);
        const int dx = std::abs (t.x1 - t.x2), dy = std::abs (t.y1 - t.y2);
        if (dx == dy)
          {
            const Expr diag = select (
                color (x + 1, y) == first && color (x, y + 1) == first, 2, 1);
            accept = accept && diag != dx;
          }
        const Expr diff
            = abs (raw (x + t.x1, y + t.y1) - raw (x + t.x2, y + t.y2))
              * t.weight;
        for (int direction = 0; direction < 8; direction++)
          if (t.directions & (1 << direction))
            gradient[direction] += select (accept, diff, 0.f);
      }

    Expr low = gradient[0], high = gradient[0];
    for (int i = 1; i < 8; i++)
      {
        low = min (low, gradient[i]);
        high = max (high, gradient[i]);
      }
    const Expr threshold = low + .5f * high;
    const Expr site = color (x, y);
    Expr count = 0.f;
    Pixel sum = { 0.f, 0.f, 0.f, 0.f };
    constexpr int offsets[8][2]
        = { { -1, -1 }, { 0, -1 }, { 1, -1 }, { 1, 0 },
            { 1, 1 },   { 0, 1 },  { -1, 1 }, { -1, 0 } };
    for (int i = 0; i < 8; i++)
      {
        const auto [dx, dy] = offsets[i];
        const Expr keep = gradient[i] <= threshold;
        const Expr pair = color (x + dx, y + dy) != site
                          && color (x + 2 * dx, y + 2 * dy) == site;
        const Expr mean = .5f * (raw (x, y) + raw (x + 2 * dx, y + 2 * dy));
        count += select (keep, 1.f, 0.f);
        for (int k = 0; k < 4; k++)
          {
            const Expr value
                = select (pair && site == k, mean, linear (x + dx, y + dy, k));
            sum[k] += select (keep, value, 0.f);
          }
      }
    const Expr known = mux (site, { sum[0], sum[1], sum[2], sum[3] });
    Pixel result;
    for (int k = 0; k < 4; k++)
      result[k] = select (edge (x, y) < 2 || high == 0.f, linear (x, y, k),
                          raw (x, y) + (sum[k] - known) / count);
    return result;
  }

  Pixel
  rgb (const Pixel &p) const
  {
    const Expr green = select (xtrans, p[1], .5f * (p[1] + p[3]));
    return { max (0.f, p[0]), max (0.f, green), max (0.f, p[2]), 0.f };
  }

  void
  write (GeneratorOutput<Buffer<float, 3>> &output, const Target &target,
         const Pixel &result, bool full)
  {
    output (x, y, c) = mux (c, { result[0], result[1], result[2], 1.f });
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    Var xi, yi;
    const bool gpu = target.has_gpu_feature ();
    const int lanes = target.natural_vector_size<float> ();
    constexpr int block = 16;
    if (gpu)
      output.gpu_tile (x, y, xi, yi, block, block, TailStrategy::GuardWithIf);
    else
      output.tile (x, y, xi, yi, 128, 64, TailStrategy::GuardWithIf)
          .vectorize (xi, lanes, TailStrategy::GuardWithIf)
          .parallel (y);

    const auto stage = [&] (Func f, int halo)
      {
        f.compute_at (output, x);
        if (gpu)
          {
            // the Vulkan runtime accepts only one dynamic shared allocation
            // per kernel
            const int span = block + 2 * halo;
            f.bound_extent (x, span)
                .bound_extent (y, span)
                .tile (x, y, xi, yi, block, block, TailStrategy::GuardWithIf)
                .gpu_threads (xi, yi);
          }
        else
          f.vectorize (x, lanes, TailStrategy::GuardWithIf);
      };
    stage (raw, full ? 2 : 1);
    stage (color, full ? 2 : 1);
    if (full)
      {
        linear.bound (c, 0, 4).reorder (c, x, y).unroll (c);
        stage (linear, 1);
      }
  }
};

class Vng : public Generator<Vng>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<int> four{ "four" };
  Input<float[12]> camera{ "camera" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Mosaic mosaic (input, sensor, four);
    const Pixel p = mosaic.refine ();
    Pixel result = mosaic.rgb (p);
    const auto rgb = dt::transform (
        camera, { max (0.f, p[0]), max (0.f, p[1]), max (0.f, p[2]) });
    const Expr fourth = max (0.f, p[3]);
    for (int k = 0; k < 3; k++)
      result[k]
          = select (four != 0, rgb[k] + camera[9 + k] * fourth, result[k]);
    mosaic.write (output, get_target (), result, true);
  }
};

class Linear : public Generator<Linear>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Mosaic mosaic (input, sensor, 0);
    Pixel p;
    for (int k = 0; k < 4; k++)
      p[k] = mosaic.linear (mosaic.x, mosaic.y, k);
    mosaic.write (output, get_target (), mosaic.rgb (p), false);
  }
};
}

HALIDE_REGISTER_GENERATOR (Vng, dt_demosaic_vng)
HALIDE_REGISTER_GENERATOR (Linear, dt_demosaic_linear)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
