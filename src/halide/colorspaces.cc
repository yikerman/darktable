/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

template<bool ToLab>
class Convert : public Generator<Convert<ToLab>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float[9]> matrix{ "matrix" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const dt::RGB v = { input(x, y, 0), input(x, y, 1), input(x, y, 2) };
    const dt::RGB result = ToLab ? dt::xyz_to_lab(dt::transform(matrix, v))
                                 : dt::transform(matrix, dt::lab_to_xyz(v));
    output(x, y, c) = mux(c, { result[0], result[1], result[2], input(x, y, 3) });
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Convert<true>, dt_rgb_to_lab)
HALIDE_REGISTER_GENERATOR(Convert<false>, dt_lab_to_rgb)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
