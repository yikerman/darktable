/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "pointwise.h"
#include "reduction.h"

namespace
{
using namespace Halide;

template<bool Automatic>
class Levels : public Generator<Levels<Automatic>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float[3]> settings{ "settings" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    const Target device_target = this->get_target();
    Var x, y, c;
    Expr black = settings[0], range = settings[1], gamma = settings[2];
    if constexpr(Automatic)
    {
      // the input covers the analysis domain even for a smaller output window
      constexpr int n = 16384;
      Var i;
      const Expr width = input.dim(0).extent(), height = input.dim(1).extent();
      RDom r(input.dim(0).min(), width, input.dim(1).min(), height);
      const Expr bin = dt::lightness_bin(input(r.x, r.y, 0), cast<float>(n - 1));
      Func counts;
      counts(i) = cast<uint32_t>(0);
      counts(clamp(saturating_cast<int>(bin), 0, n - 1)) += cast<uint32_t>(1);
      counts.compute_root().bound(i, 0, n);
      dt::schedule_histogram_1d(device_target, counts, i, r);

      // each percentile is the number of bins whose cumulative count is below it
      const Expr pixels = cast<float>(width * height);
      const Expr lo = pixels * settings[0] / 100.f, hi = pixels * settings[2] / 100.f;
      RDom k(0, n - 1);
      Func scan;
      scan() = Tuple(cast<uint32_t>(0), 0, 0);
      const Expr total = scan()[0] + counts(k);
      scan() = Tuple(total, scan()[1] + select(total < lo, 1, 0), scan()[2] + select(total < hi, 1, 0));
      scan.compute_root();
      if(device_target.has_gpu_feature())
      {
        scan.gpu_single_thread();
        scan.update().gpu_single_thread();
      }
      const Expr valid = scan()[2] > scan()[1];
      black = select(valid, scan()[1] / float(n - 1), 0.f);
      range = select(valid, scan()[2] / float(n - 1) - black, 1.f);
      gamma = select(valid, pow(10.f, 2.f * settings[1] / 100.f - 1.f), 1.f);
    }

    const Expr lightness = input(x, y, 0);
    const Expr mapped = 100.f * dt::levels(lightness / 100.f, black, range, gamma);
    const Expr scale = mapped / max(lightness, .01f);
    output(x, y, c) = mux(c, { mapped, input(x, y, 1) * scale, input(x, y, 2) * scale, input(x, y, 3) });
    dt::schedule_rgba(device_target, input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Levels<false>, dt_levels)
HALIDE_REGISTER_GENERATOR(Levels<true>, dt_levels_auto)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
