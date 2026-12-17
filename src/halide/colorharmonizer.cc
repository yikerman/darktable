/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gamut.h"
#include "gaussian.h"
#include "pointwise.h"
#include "ucs.h"

namespace
{
using namespace Halide;

template<bool Smooth>
class ColorHarmonizer : public Generator<ColorHarmonizer<Smooth>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<Buffer<float, 1>> gamut{ "gamut" };
  GeneratorInput<float[9]> to_xyz{ "to_xyz" }, from_xyz{ "from_xyz" };
  GeneratorInput<float[4]> nodes{ "nodes" }, saturation{ "saturation" };
  GeneratorInput<int> count{ "count" };
  GeneratorInput<float> falloff{ "falloff" }, strength{ "strength" }, cutoff{ "cutoff" };
  GeneratorInput<float> white{ "white" };
  dt::Gaussian gaussian;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  Func corrections(Var x, Var y, Var c, Expr hue)
  {
    // consider both paths around the circle to avoid a discontinuity opposite a lone node
    Expr diff[4], nearest = 1.f;
    for(int i = 0; i < 4; i++)
    {
      const Expr d = nodes[i] - hue;
      diff[i] = d - floor(d + .5f);
      nearest = min(nearest, select(i < count, abs(diff[i]), 1.f));
    }
    Expr total = 0.f, shift = 0.f, sat = 0.f;
    for(int i = 0; i < 4; i++)
    {
      const Expr other = diff[i] - select(diff[i] < 0.f, -1.f, 1.f);
      for(const Expr &d : { diff[i], other })
      {
        // blend candidates within one percent of a turn of the nearest distance
        const Expr a = select(i < count, max(1.f - (abs(d) - nearest) / .01f, 0.f), 0.f);
        const Expr w = a * exp(-d * d * falloff);
        total += a;
        shift += w * d;
        sat += w * (saturation[i] - 1.f);
      }
    }
    Func map;
    map(x, y, c) = select(c == 0, shift, sat) / total;
    if constexpr(Smooth)
    {
      const Target device_target = this->get_target();
      map.compute_root().bound(c, 0, 2).reorder(c, x, y).unroll(c);
      if(device_target.has_gpu_feature())
      {
        Var xi, yi;
        map.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
      else
        map.vectorize(x, device_target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
      return gaussian.blur(device_target, input, map, 2);
    }
    return map;
  }

  void generate()
  {
    Var x, y, c;
    gamut.dim(0).set_min(0);
    dt::RGB rgb;
    for(int i = 0; i < 3; i++) rgb[i] = max(input(x, y, i), 0.f);
    const dt::RGB jch = dt::xyz_to_ucs(dt::transform(to_xyz, rgb), white);
    constexpr float pi = 3.141592653589793f;
    const Expr hue = (jch[2] + pi) / (2.f * pi);
    const Func map = corrections(x, y, c, hue);
    const Expr weight = jch[1] / (jch[1] + cutoff + 1e-5f);
    const Expr shifted = hue + map(x, y, 0) * strength * weight;
    const Expr angle = (shifted - floor(shifted)) * (2.f * pi) - pi;
    const Expr chroma = max(jch[1] * (1.f + map(x, y, 1) * weight), 0.f);

    // keep the relative excess for colors already outside the working gamut
    const Expr current = dt::ucs_chroma(jch[0] * white, max(dt::lookup_gamut(gamut, jch[2]), FLT_MIN), white);
    const Expr shifted_limit = dt::ucs_chroma(jch[0] * white, max(dt::lookup_gamut(gamut, angle), FLT_MIN), white);
    const Expr limit = shifted_limit * max(1.f, jch[1] / max(current, FLT_MIN));
    const dt::RGB xyz = dt::ucs_to_xyz({ jch[0], min(chroma, limit), angle }, white);
    const dt::RGB result = dt::transform(from_xyz, xyz);
    output(x, y, c) = mux(c, { result[0], result[1], result[2], input(x, y, 3) });
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(ColorHarmonizer<false>, dt_colorharmonizer)
HALIDE_REGISTER_GENERATOR(ColorHarmonizer<true>, dt_colorharmonizer_smooth)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
