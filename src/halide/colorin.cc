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

class Colorin : public Generator<Colorin>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[3]> correction{ "correction" };
  Input<float[9]> matrix{ "matrix" }, from_gamut{ "from_gamut" };
  Input<int32_t> blue_mapping{ "blue_mapping" }, clip{ "clip" }, output_rgb{ "output_rgb" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    dt::RGB cam;
    for(int k = 0; k < 3; k++) cam[k] = input(x, y, k) * correction[k];

    const Expr sum = cam[0] + cam[1] + cam[2];
    const Expr blue = cam[2] / sum;
    const Expr delta = select(blue_mapping != 0 && sum > 0.f && blue > .5f,
                              (blue - .5f) * 2.f * min(1.f, sum * 2.f) * .11f, 0.f);
    cam[1] += delta;
    cam[2] -= delta;

    dt::RGB linear = dt::transform(matrix, cam);
    dt::RGB clipped;
    for(int k = 0; k < 3; k++) clipped[k] = clamp(linear[k], 0.f, 1.f);
    const dt::RGB mapped = dt::transform(from_gamut, clipped);
    for(int k = 0; k < 3; k++) linear[k] = select(clip != 0, mapped[k], linear[k]);

    const dt::RGB lab = dt::xyz_to_lab(linear);
    output(x, y, c) = select(output_rgb != 0,
                             mux(c, { linear[0], linear[1], linear[2], input(x, y, 3) }),
                             mux(c, { lab[0], lab[1], lab[2], 0.f }));
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Colorin, dt_colorin)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
