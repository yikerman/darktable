/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "noise.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class Clone : public Generator<Clone>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> left{ "left" }, top{ "top" }, width{ "width" },
      height{ "height" }, sx{ "sx" }, sy{ "sy" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr i = x - left, j = y - top;
    const auto source = BoundaryConditions::repeat_edge (input);
    output (x, y, c)
        = select (c != 3 && i >= 0 && i < width && j >= 0 && j < height,
                  source (sx + i, sy + j, c), input (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class Noise : public Generator<Noise>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<uint32_t> seed{ "seed" };
  Input<float> amplitude{ "amplitude" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr value = input (x, y, c);
    const Expr noise = dt::tea_noise (cast<uint32_t> (x) ^ seed, y);
    output (x, y, c) = select (c == 3, value, value + amplitude * noise);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (Clone, dt_clone_patch)
HALIDE_REGISTER_GENERATOR (Noise, dt_seeded_noise)
