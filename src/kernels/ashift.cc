/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

class AshiftGamma : public Generator<AshiftGamma>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };
  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c)
        = select (c == 3, 0.f, pow (max (0.f, input (x, y, c)), .45f));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

// line segment detector, Grompone von Gioi et al., IPOL 2012
class AshiftFeatures : public Generator<AshiftFeatures>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> edges{ "edges" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::interleaved_rgba (input);
    Func gray, sobel, rows, blur;
    const Expr u = x + input.dim (0).min (), v = y + input.dim (1).min ();
    const Expr w = input.dim (0).extent (), h = input.dim (1).extent ();
    gray (x, y) = 256.f
                  * (.3f * input (u, v, 0) + .59f * input (u, v, 1)
                     + .11f * input (u, v, 2));
    Expr gx = 0.f, gy = 0.f;
    for (int i = -1; i <= 1; ++i)
      {
        const Expr a = clamp (x, 1, w - 2), b = clamp (y, 1, h - 2);
        gx += (i ? 1 : 2) * (gray (a + 1, b + i) - gray (a - 1, b + i));
        gy += (i ? 1 : 2) * (gray (a + i, b + 1) - gray (a + i, b - 1));
      }
    sobel (x, y) = select (edges != 0, sqrt (gx * gx + gy * gy), gray (x, y));
    auto smooth = [] (Var k, Expr extent, auto sample)
      {
        Expr sum = 0.f, norm = 0.f;
        const Expr center = k / .99f;
        for (int i = -3; i <= 3; ++i)
          {
            const Expr at = cast<int> (center + .5f) + i;
            const Expr d = (at - center) * (.99f / .6f);
            const Expr weight = exp (-.5f * d * d);
            const Expr j = at % (2 * extent);
            sum += weight
                   * sample (
                       clamp (min (j, 2 * extent - 1 - j), 0, extent - 1));
            norm += weight;
          }
        return sum / norm;
      };
    rows (x, y) = smooth (x, w, [&] (Expr i) { return sobel (i, y); });
    blur (x, y) = smooth (y, h, [&] (Expr i) { return rows (x, i); });
    const Expr a = blur (x + 1, y + 1) - blur (x, y),
               b = blur (x + 1, y) - blur (x, y + 1);
    const Expr dx = b - a, dy = a + b, norm = .5f * sqrt (dx * dx + dy * dy);
    Func feature, rank;
    feature (x, y) = Tuple (norm, atan2 (dy, dx));
    // each row carries only detected features past the analysis boundary
    RDom i (0, output.dim (0).extent () - 1);
    rank (x, y) = 0;
    rank (i + 1, y)
        = rank (i, y) + select (feature (i, y)[0] > 5.226252f, 1, 0);
    output (x, y, c) = undef<float> ();
    output (0, y, 0) = cast<float> (rank (output.dim (0).extent () - 1, y));
    const Expr pos = clamp (rank (i, y) + 1, 1, output.dim (0).extent () - 1);
    output (pos, y, c)
        = mux (c, { cast<float> (i), feature (i, y)[0], feature (i, y)[1] });
    for (auto f : { gray, sobel, rows, blur, feature })
      f.compute_root ().parallel (y).vectorize (x, 8,
                                                TailStrategy::GuardWithIf);
    rank.compute_root ();
    rank.update ().parallel (y);
    output.update (0).parallel (y);
    output.update (1).reorder (c, i, y).parallel (y);
  }
};
}
HALIDE_REGISTER_GENERATOR (AshiftGamma, dt_ashift_gamma)
HALIDE_REGISTER_GENERATOR (AshiftFeatures, dt_ashift_features)
