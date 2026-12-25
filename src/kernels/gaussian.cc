/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gaussian.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

class LabGaussian : public Generator<LabGaussian>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Gaussian filter;
  Input<int> unbound{ "unbound" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func src;
    src (x, y, c) = input (x, y, c);
    const Func blurred
        = filter.blur (get_target (), input, src, 4, dt::LabClamp{ unbound });
    output (x, y, c) = blurred (x, y, c);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (LabGaussian, dt_gaussian_lab)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
