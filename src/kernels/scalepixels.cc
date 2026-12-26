/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "warp.h"

namespace
{
using namespace Halide;

class ScalePixels : public Generator<ScalePixels>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<bool> vertical{ "vertical" };
  Input<int> first{ "first" }, extent{ "extent" };
  Input<int> output_first{ "output_first" }, output_extent{ "output_extent" };
  Input<int> direction{ "direction" };
  Input<float> source_step{ "source_step" };
  Input<bool> coverage{ "coverage" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr location = select (vertical, y, x) - output_first;
    const Expr index
        = select (direction > 0, location, output_extent - 1 - location);
    const Expr center = strict_float (index * source_step);
    const Expr width = select (coverage, 2, 3);
    const Expr base = cast<int> (floor (center)) + 1 - width;
    Expr value = 0.f, norm = 0.f;
    for (int i = 0; i < 6; ++i)
      {
        const Expr tap = base + i;
        const Expr w
            = select (i < 2 * width,
                      dt::warp_weight (center - tap, width, !coverage), 0.f);
        const Expr reflected = dt::warp_index (tap, extent);
        const Expr src
            = first
              + select (direction > 0, reflected, extent - 1 - reflected);
        const Expr sx = clamp (select (vertical, x, src), input.dim (0).min (),
                               input.dim (0).max ());
        const Expr sy = clamp (select (vertical, src, y), input.dim (1).min (),
                               input.dim (1).max ());
        value += w * input (sx, sy, c);
        norm += w;
      }
    const Expr sample = value / norm;
    output (x, y, c) = select (coverage, clamp (sample, 0.f, 1.f), sample);
    dt::schedule_geometry (get_target (), input, output, x, y, c);
    output.specialize (vertical && coverage);
    output.specialize (vertical);
    output.specialize (coverage);
  }
};
}

HALIDE_REGISTER_GENERATOR (ScalePixels, dt_scalepixels)
