/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

template <typename T> class JPEG2000 : public Generator<JPEG2000<T>>
{
public:
  GeneratorInput<Buffer<int32_t, 2>[4]> planes{ "planes" };
  GeneratorInput<int[4]> bias{ "bias" };
  GeneratorInput<float[4]> scale{ "scale" };
  GeneratorInput<int> dx{ "dx" }, dy{ "dy" }, x0{ "x0" }, y0{ "y0" },
      sycc{ "sycc" }, alpha{ "alpha" };
  GeneratorOutput<Buffer<T, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Expr v[4];
    for (int i = 0; i < 4; ++i)
      {
        const auto plane = planes[i];
        Expr u = x, w = y;
        if (i == 1 || i == 2)
          {
            u = clamp (select (dx == 2, (x - x0) / 2, x), 0,
                       plane.dim (0).extent () - 1);
            w = clamp (select (dy == 2, (y - y0) / 2, y), 0,
                       plane.dim (1).extent () - 1);
          }
        v[i] = cast<float> (plane (u, w) + bias[i]) * scale[i];
        if (i == 1 || i == 2)
          v[i] = select (x < x0 || y < y0, 0.f, v[i]);
      }
    if constexpr (std::is_same_v<T, uint16_t>)
      {
        const Expr ink
            = select (c == 0, v[0], c == 1, v[1], c == 2, v[2], v[3]);
        output (x, y, c) = saturating_cast<uint16_t> (round (ink * 65535.f));
      }
    else
      {
        // IEC 61966-2-1 amendment 1, sYCC inverse with chroma already centered
        const Expr rgb = select (c == 0, v[0], c == 1, v[1], v[2]);
        const Expr ycc
            = v[0]
              + select (c == 0, 1.402f * v[2], c == 1,
                        -.344136f * v[1] - .714136f * v[2], 1.772f * v[1]);
        const Expr color = select (sycc != 0, clamp (ycc, 0.f, 1.f), rgb);
        const Expr a = select (alpha == 0, 1.f, v[3]);
        output (x, y, c) = select (c == 3, a, alpha == 2,
                                   select (a > 0.f, color / a, 0.f), color);
      }
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    const Target target = this->get_target ();
    if (target.has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      output
          .vectorize (x, target.natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
  }
};
}

HALIDE_REGISTER_GENERATOR (JPEG2000<float>, dt_unpack_j2k)
HALIDE_REGISTER_GENERATOR (JPEG2000<uint16_t>, dt_unpack_j2k_cmyk)
