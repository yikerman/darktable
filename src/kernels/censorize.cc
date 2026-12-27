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
      last_x{ "last_x" }, last_y{ "last_y" }, radius{ "radius" };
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
    const auto axis = [&] (Expr p, Expr origin, Expr end, int dim)
      {
        const Expr span = end - origin;
        const Expr step
            = max (radius + min (radius, max (span - radius, 0)), 1);
        const Expr start
            = (clamp (p - origin, 0, max (span - 1, 0)) / step) * step;
        const auto sample = [&] (Expr offset)
          {
            return clamp (origin + start + min (offset, span - start),
                          input.dim (dim).min (), input.dim (dim).max ());
          };
        return std::array<Expr, 3>{ sample (0), sample (radius),
                                    sample (step) };
      };
    const auto [x0, xc, x1] = axis (x, origin_x, last_x, 0);
    const auto [y0, yc, y1] = axis (y, origin_y, last_y, 1);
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
    output (x, y, c) = select (c == 3, input (x, y, c), noise == 0.f, value,
                               max (value * gain, 0.f));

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
