/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "reduction.h"

namespace
{
using namespace Halide;

template <typename Stage>
void
_schedule (const Target &device_target, Stage stage, Var x, Var y)
{
  if (device_target.has_gpu_feature ())
    {
      Var xi, yi;
      stage.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    stage
        .vectorize (x, device_target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

struct Detector
{
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  GeneratorInput<float> threshold{ "threshold" }, multiplier{ "multiplier" };
  GeneratorInput<int> required{ "required" };

  Func
  corrections (const Target &device_target, Var x, Var y)
  {
    input.dim (0).set_stride (input.dim (2).extent ());
    input.dim (2).set_min (0).set_stride (1);
    const Expr radius = select (sensor.filters == 0, 1, 2);
    const Func src = BoundaryConditions::repeat_edge (input);

    // X-Trans uses the first four matching sites in order of increasing
    // distance
    constexpr int search[][2]
        = { { -1, 0 }, { 1, 0 },   { 0, -1 },  { 0, 1 },  { -1, -1 },
            { -1, 1 }, { 1, -1 },  { 1, 1 },   { -2, 0 }, { 2, 0 },
            { 0, -2 }, { 0, 2 },   { -2, -1 }, { -2, 1 }, { 2, -1 },
            { 2, 1 },  { -1, -2 }, { 1, -2 },  { -1, 2 }, { 1, 2 } };
    Var n;
    Func offsets;
    Expr found = 0, dx = 0, dy = 0;
    for (const auto &p : search)
      {
        const Expr same
            = sensor.color (x, y) == sensor.color (x + p[0], y + p[1]);
        const Expr take = same && found == n;
        dx = select (take, p[0], dx);
        dy = select (take, p[1], dy);
        found += cast<int> (same);
      }
    offsets (x, y, n) = Tuple (dx, dy);
    offsets.compute_root ().reorder (n, x, y);
    if (device_target.has_gpu_feature ())
      offsets.gpu_blocks (y).gpu_threads (x);

    const Expr center = src (x, y, 0);
    const Expr inside = x >= input.dim (0).min () + radius
                        && x <= input.dim (0).max () - radius
                        && y >= input.dim (1).min () + radius
                        && y <= input.dim (1).max () - radius;
    Expr count = 0, replacement = 0.f;
    for (int i = 0; i < 4; ++i)
      {
        const auto offset = offsets (x % 6, y % 6, i);
        const Expr u
            = x
              + select (sensor.filters == 9, offset[0], search[i][0] * radius);
        const Expr v
            = y
              + select (sensor.filters == 9, offset[1], search[i][1] * radius);
        const Expr other = src (u, v, 0);
        const Expr take = center * multiplier > other;
        count += cast<int> (take);
        replacement = max (replacement, select (take, other, 0.f));
      }
    Func correction;
    // replacements are nonnegative even when all qualifying neighbors are
    // negative
    correction (x, y) = select (
        inside && center > threshold && count >= required, replacement, -1.f);
    return correction;
  }
};

template <bool mark> class Hotpixels : public Generator<Hotpixels<mark>>
{
public:
  Detector detector;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = this->get_target ();
    Func correction = detector.corrections (device_target, x, y);
    const Expr corrected = correction (x, y);
    Expr value
        = select (corrected >= 0.f, corrected, detector.input (x, y, c));
    if constexpr (mark)
      {
        _schedule (device_target, correction.compute_root (), x, y);
        const Func src = BoundaryConditions::repeat_edge (detector.input);
        const auto &sensor = detector.sensor;
        // the rightmost hot site wins when marks or corrections overlap
        RDom dx (-10, 21);
        const Expr same = dx == 0 || sensor.filters == 0
                          || select (sensor.filters == 9,
                                     abs (dx) >= 2
                                         && sensor.color (x + dx, y)
                                                == sensor.color (x, y),
                                     (dx & 1) == 0);
        const Expr neighbor = x + dx;
        const auto row = detector.input.dim (0);
        const Expr inside = neighbor >= row.min () && neighbor <= row.max ();
        const Expr repaired
            = correction (clamp (neighbor, row.min (), row.max ()), y);
        const Expr last
            = maximum (select (inside && same && repaired >= 0.f, dx, -11));
        value = select (last > -11 && last != 0, src (x + last, y, 0), value);
      }
    output (x, y, c) = value;
    const Expr channels = detector.input.dim (2).extent ();
    output.dim (0).set_stride (channels);
    output.dim (2).set_bounds (0, channels).set_stride (1);
    _schedule (device_target, output.reorder (c, x, y), x, y);
  }
};

class Count : public Generator<Count>
{
public:
  Detector detector;
  Input<Buffer<float, 3>> processed{ "processed" };
  Output<Buffer<uint32_t, 0>> count{ "count" };

  void
  generate ()
  {
    Var x, y, c;
    // marks can overwrite corrected pixels, so count detections in the output
    // window
    Func fixed;
    const Func correction = detector.corrections (get_target (), x, y);
    fixed (x, y, c) = cast<uint32_t> (correction (x, y) >= 0.f);
    count () = dt::sum_channels (get_target (), processed, fixed, 1) (0);
    processed.dim (0).set_stride (detector.input.dim (2).extent ());
    if (get_target ().has_gpu_feature ())
      count.gpu_single_thread ();
  }
};
}

HALIDE_REGISTER_GENERATOR (Hotpixels<false>, dt_hotpixels)
HALIDE_REGISTER_GENERATOR (Hotpixels<true>, dt_hotpixels_mark)
HALIDE_REGISTER_GENERATOR (Count, dt_hotpixels_count)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
