/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "gamut.h"
#include "pointwise.h"
#include "ucs.h"

namespace
{
using namespace Halide;

// forward and backward recurrences of the zero-order filter in common/gaussian.c
// run down independent columns. Transposing the result lets the other axis reuse it
static Func _blur_columns(Func src, Expr origin, Expr extent, Expr sigma, const Target &target)
{
  const Expr alpha = 1.695f / sigma;
  const Expr e = exp(-alpha), e2 = exp(-2.f * alpha);
  const Expr k = (1.f - e) * (1.f - e) / (1.f + 2.f * alpha * e - e2);
  const Expr a0 = k, a1 = k * (alpha - 1.f) * e, a2 = k * (alpha + 1.f) * e, a3 = -k * e2;
  const Expr b1 = -2.f * e, b2 = e2;
  const Expr first = (a0 + a1) / (1.f + b1 + b2), last = (a2 + a3) / (1.f + b1 + b2);

  Var x, y, c;
  RDom r(0, extent);
  const Expr end = origin + extent - 1;
  Func scan, result;
  scan(x, y, c) = Tuple(first * src(x, origin, c), last * src(x, end, c));
  const Expr forward = a0 * src(x, origin + r, c) + a1 * src(x, max(origin, origin + r - 1), c);
  const Expr backward = a2 * src(x, min(end, end - r + 1), c) + a3 * src(x, min(end, end - r + 2), c);
  scan(x, r, c) = Tuple(forward - b1 * scan(x, r - 1, c)[0] - b2 * scan(x, r - 2, c)[0],
                        backward - b1 * scan(x, r - 1, c)[1] - b2 * scan(x, r - 2, c)[1]);
  result(y, x, c) = scan(x, y - origin, c)[0] + scan(x, end - y, c)[1];

  scan.compute_root().bound(c, 0, 2).reorder(c, y, x).unroll(c);
  scan.update().reorder(c, r, x).unroll(c);
  if(target.has_gpu_feature())
  {
    Var xi;
    scan.gpu_tile(x, xi, 128, TailStrategy::GuardWithIf);
    scan.update().gpu_tile(x, xi, 128, TailStrategy::GuardWithIf);
  }
  else
  {
    scan.parallel(x);
    scan.update().parallel(x);
  }
  return result;
}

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
  GeneratorInput<float> white{ "white" }, sigma{ "sigma" };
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
      const Target target = this->get_target();
      map.compute_root().bound(c, 0, 2).reorder(c, x, y).unroll(c);
      if(target.has_gpu_feature())
      {
        Var xi, yi;
        map.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
      else
        map.vectorize(x, target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
      Func vertical = _blur_columns(map, input.dim(1).min(), input.dim(1).extent(), sigma, target);
      return _blur_columns(vertical, input.dim(0).min(), input.dim(0).extent(), sigma, target);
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
    const Expr target = dt::ucs_chroma(jch[0] * white, max(dt::lookup_gamut(gamut, angle), FLT_MIN), white);
    const Expr limit = target * max(1.f, jch[1] / max(current, FLT_MIN));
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
