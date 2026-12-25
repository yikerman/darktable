/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gaussian.h"
#include "noise.h"
#include "pointwise.h"

#include <type_traits>

namespace
{
using namespace Halide;

struct Plain
{
};

template <typename Filter>
class Censorize : public Generator<Censorize<Filter>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<int> origin_x{ "origin_x" }, origin_y{ "origin_y" },
      radius{ "radius" };
  GeneratorInput<float> noise{ "noise" };
  Filter filter;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func image;
    image (x, y, c) = input (x, y, c);
    if constexpr (std::is_same_v<Filter, dt::Gaussian>)
      {
        const auto limit
            = [] (Expr value, Expr) { return clamp (value, 0.f, FLT_MAX); };
        image = filter.blur (this->get_target (), input, image, 4, limit);
      }

    // the final row or column belongs to the preceding block even when
    // the image edge lands exactly on a block boundary
    const Expr step = max (2 * radius, 1);
    const auto start = [&] (Expr p, Expr origin, int axis)
      {
        const Expr end = input.dim (axis).max ();
        const Expr first = origin + (min (p, end - 1) - origin) / step * step;
        return clamp (first, input.dim (axis).min (), end);
      };
    const Expr x0 = start (x, origin_x, 0), y0 = start (y, origin_y, 1);
    const Expr xc = min (x0 + radius, input.dim (0).max ()),
               yc = min (y0 + radius, input.dim (1).max ());
    const Expr x1 = min (x0 + step, input.dim (0).max ()),
               y1 = min (y0 + step, input.dim (1).max ());
    // scale before adding to avoid overflow. Reassociation can turn a
    // near-zero green mean into zero, which blacks out the entire block
    const Expr mean
        = strict_float (image (x0, y0, c) / 5.f + image (x1, y0, c) / 5.f
                        + image (xc, yc, c) / 5.f + image (x0, y1, c) / 5.f
                        + image (x1, y1, c) / 5.f);
    Func pixel;
    pixel (x, y, c) = select (radius == 0, image (x, y, c), mean);

    const Expr i = y - origin_y, j = x - origin_x;
    auto state = dt::noise_state (i, j);
    const Expr flip = ((i | j) & 1) != 0;
    // the green factor cancels in the noise ratio except at zero, where
    // the original fmaxf of the undefined ratio returned black
    const Expr gain = select (pixel (x, y, 1) == 0.f, 0.f,
                              dt::gaussian_noise (1.f, noise, flip, state));
    const Expr value = pixel (x, y, c);
    output (x, y, c)
        = select (c == 3 || noise == 0.f, value, max (value * gain, 0.f));

    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
    output.specialize (radius == 0).specialize (noise == 0.f);
    output.specialize (noise == 0.f);
  }
};
}

HALIDE_REGISTER_GENERATOR (Censorize<Plain>, dt_censorize)
HALIDE_REGISTER_GENERATOR (Censorize<dt::Gaussian>, dt_censorize_blur)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
