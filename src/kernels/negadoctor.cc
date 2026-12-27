/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include <array>
#include <cmath>
#include <limits>

namespace
{
using namespace Halide;

constexpr float threshold = 0x1p-32f;

class Negadoctor : public Generator<Negadoctor>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[3]> dmin{ "dmin" }, wb_high{ "wb_high" }, offset{ "offset" };
  Input<float> exposure{ "exposure" }, black{ "black" };
  Input<float> grade{ "grade" }, soft_clip{ "soft_clip" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr base = mux (c, { dmin[0], dmin[1], dmin[2] });
    const Expr gain = mux (c, { wb_high[0], wb_high[1], wb_high[2] });
    const Expr bias = mux (c, { offset[0], offset[1], offset[2] });
    const Expr sample = input (x, y, c);
    const Expr density = base / max (sample, threshold);
    // transmission above 1 + black always prints black
    const Expr transmission
        = exp (min (bias * std::log (10.f) - gain * log (density), 1.f));
    const Expr paper
        = pow (max (-(exposure * transmission + black), 0.f), grade);
    const Expr span = 1.f - soft_clip;
    const Expr rolloff
        = 1.f
          - span * exp ((soft_clip - paper) / select (span == 0, 1.f, span));
    output (x, y, c)
        = select (c == 3, sample, paper > soft_clip, rolloff, paper);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class FilmPick : public Generator<FilmPick>
{
public:
  Input<float[3]> rgb{ "rgb" }, base{ "base" }, shadows{ "shadows" },
      illuminant{ "illuminant" };
  Input<float> dmax{ "dmax" }, offset{ "offset" }, black{ "black" };
  Output<Buffer<float, 1>> result{ "result" };

  void
  generate ()
  {
    std::array<Expr, 3> density, white, paper, exposure;
    for (int c = 0; c < 3; ++c)
      {
        density[c] = log (base[c] / max (rgb[c], threshold)) / std::log (10.f);
        const Expr normalized = density[c] / dmax;
        const Expr correction = offset * shadows[c];
        white[c] = abs (correction - normalized);
        paper[c] = exp (min (1.f, std::log (10.f) * (correction - normalized)
                                      * illuminant[c]))
                   - .9f;
        // print exposure uses the unscaled bias (negadoctor.c:769,795)
        exposure[c] = 1.f + black
                      - exp (min (1.f, std::log (10.f)
                                           * (correction
                                              - normalized * illuminant[c])));
      }
    const Expr low = min (density[0], density[1], density[2]);
    const Expr high = max (white[0], white[1], white[2]);
    const auto ratio = [] (Expr a, Expr b)
      {
        return select (b == 0, std::numeric_limits<float>::quiet_NaN (),
                       a / b);
      };
    Expr ev = min (.96f / exposure[0], .96f / exposure[1], .96f / exposure[2]);
    Var i;
    result (i)
        = mux (i, { ratio (low, density[0]), ratio (low, density[1]),
                    ratio (low, density[2]), ratio (high, white[0]),
                    ratio (high, white[1]), ratio (high, white[2]),
                    max (density[0], density[1], density[2]), low / dmax,
                    max (paper[0], paper[1], paper[2]),
                    select (min (exposure[0], exposure[1], exposure[2]) <= 0,
                            std::numeric_limits<float>::quiet_NaN (),
                            log (clamp (ev, .5f, 2.f)) / std::log (2.f)) });
    result.dim (0).set_bounds (0, 10);
    result.bound (i, 0, 10).unroll (i);
  }
};
}

HALIDE_REGISTER_GENERATOR (Negadoctor, dt_negadoctor)
HALIDE_REGISTER_GENERATOR (FilmPick, dt_negadoctor_pick)
