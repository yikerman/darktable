/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <Halide.h>

namespace
{
using namespace Halide;

// a Euclidean disk intersects a column iff the nearest seed on that
// column is within the remaining vertical reach of the disk
class MaskOffset : public Generator<MaskOffset>
{
public:
  Input<Buffer<float, 3>> mask{ "mask" };
  Input<float> radius{ "radius" };
  Input<int> grow{ "grow" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr width = mask.dim (0).extent (), height = mask.dim (1).extent ();
    for (int d : { 0, 1 })
      {
        mask.dim (d).set_min (0);
        output.dim (d).set_bounds (0, mask.dim (d).extent ());
      }
    mask.dim (2).set_bounds (0, 1).set_stride (1);
    output.dim (2).set_bounds (0, 1).set_stride (1);
    const Expr exterior = grow == 0;
    Func nearest;
    nearest (x, y) = select ((mask (x, y, 0) < .5f) == exterior, 0, 8192);
    RDom row (1, height - 1);
    nearest (x, row) = min (nearest (x, row), nearest (x, row - 1) + 1);
    const Expr opposite = height - 1 - row;
    nearest (x, opposite)
        = min (nearest (x, opposite), nearest (x, opposite + 1) + 1);
    const Expr reach = min (width - 1, cast<int> (floor (radius)));
    RDom dx (-reach, 2 * reach + 1);
    const Expr dy = nearest (clamp (x + dx, 0, width - 1), y);
    Func distance;
    distance (x, y) = minimum (dx, dx * dx + dy * dy);
    output (x, y, c)
        = select ((distance (x, y) <= radius * radius) != exterior, 1.f, 0.f);

    nearest.compute_root ().bound (x, 0, width).bound (y, 0, height);
    output.bound (c, 0, 1).reorder (c, x, y).unroll (c);
    const auto target = get_target ();
    Var xi, yi;
    if (target.has_gpu_feature ())
      {
        nearest.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        for (int i : { 0, 1 })
          nearest.update (i)
              .split (x, x, xi, 128, TailStrategy::GuardWithIf)
              .reorder (row, xi, x)
              .gpu_blocks (x)
              .gpu_threads (xi);
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        distance.compute_at (output, xi);
      }
    else
      {
        const int lanes = target.natural_vector_size<int> ();
        nearest.vectorize (x, lanes, TailStrategy::GuardWithIf).parallel (y);
        for (int i : { 0, 1 })
          nearest.update (i)
              .split (x, x, xi, lanes, TailStrategy::GuardWithIf)
              .reorder (xi, row, x)
              .vectorize (xi)
              .parallel (x);
        output.split (x, x, xi, lanes, TailStrategy::GuardWithIf)
            .vectorize (xi)
            .parallel (y);
        distance.compute_at (output, x).vectorize (x, lanes,
                                                   TailStrategy::GuardWithIf);
      }
  }
};

// Potrace's leftmost pixel is the most significant bit of a native word
class MaskBitmap : public Generator<MaskBitmap>
{
public:
  Input<Buffer<float, 3>> mask{ "mask" };
  Input<int> reverse{ "reverse" };
  Input<float> threshold{ "threshold" };
  Input<bool> below{ "below" };
  Output<Buffer<std::uint8_t, 2>> bytes{ "bytes" };
  void
  generate ()
  {
    Var x, y;

    mask.dim (2).set_bounds (0, 1).set_stride (1);
    const Expr w = mask.dim (0).extent ();
    Expr bits = 0;
    for (int i = 0; i < 8; ++i)
      {
        const Expr k = (x ^ reverse) * 8 + i;
        const Expr value = mask (mask.dim (0).min () + clamp (k, 0, w - 1),
                                 mask.dim (1).min () + y, 0);
        const Expr on
            = select (below, value < threshold, value >= threshold) && k < w;
        bits = bits | select (on, 128 >> i, 0);
      }
    bytes (x, y) = cast<std::uint8_t> (bits);
    bytes.vectorize (x, 16, TailStrategy::GuardWithIf).parallel (y);
  }
};
}
HALIDE_REGISTER_GENERATOR (MaskOffset, dt_mask_offset)
HALIDE_REGISTER_GENERATOR (MaskBitmap, dt_mask_bitmap)
