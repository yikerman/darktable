/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bilateral.h"
#include "pointwise.h"

#include <type_traits>

namespace
{
using namespace Halide;

struct Local
{
  GeneratorInput<int> filmic{ "filmic" };

  template<typename Image>
  Expr map(const Target &, const Image &, Expr lightness)
  {
    const Expr L = lightness * .01f;
    const Expr x = max(0.f, L - .004f);
    return 100.f * select(filmic != 0, x * (6.2f * x + .5f) / (x * (6.2f * x + 1.7f) + .06f),
                          L / (1.f + L));
  }
};

struct Drago
{
  GeneratorInput<float> bias_power{ "bias_power" }, target_light{ "target_light" };

  template<typename Image>
  Expr map(const Target &target, const Image &image, Expr lightness)
  {
    RDom rx(image.dim(0).min(), image.dim(0).extent());
    RDom ry(image.dim(1).min(), image.dim(1).extent());
    Var x;
    Func column, peak;
    column(x) = maximum(image(x, ry, 0));
    peak() = maximum(column(rx));
    column.compute_root();
    peak.compute_root();
    if(target.has_gpu_feature())
    {
      Var xi;
      column.gpu_tile(x, xi, 128, TailStrategy::GuardWithIf);
      peak.gpu_single_thread();
    }
    else
      column.parallel(x);

    constexpr float epsilon = .0001f;
    const Expr maximum_light = max(epsilon, peak() * .01f);
    const Expr L = lightness * .01f;
    const Expr t = L / maximum_light;
    // for fractional powers of a negative input, fmaxf in C picks epsilon
    const Expr power = select(bias_power == 0.f, 1.f, bias_power == 1.f, t,
                              t < 0.f, -1.f, pow(t, bias_power));
    return target_light * 2.302585092994046f / log(maximum_light + 1.f)
           * log(max(epsilon, L + 1.f)) / log(max(epsilon, 2.f + 8.f * power));
  }
};

struct NoDetail {};

template<typename Curve, typename Detail>
class GlobalToneMap : public Generator<GlobalToneMap<Curve, Detail>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  Curve curve;
  Detail grid;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Target device_target = this->get_target();
    Expr lightness = curve.map(device_target, input, input(x, y, 0));
    if constexpr(std::is_same_v<Detail, dt::Bilateral>)
    {
      Func guide;
      guide(x, y) = input(x, y, 0);
      lightness = max(0.f, lightness + grid.detail(device_target, input, guide, x, y));
    }
    output(x, y, c) = select(c == 0, lightness, input(x, y, c));
    dt::schedule_rgba(device_target, input, output, x, y, c);
  }
};

using Pointwise = GlobalToneMap<Local, NoDetail>;
using PointwiseDetail = GlobalToneMap<Local, dt::Bilateral>;
using DragoToneMap = GlobalToneMap<Drago, NoDetail>;
using DragoDetail = GlobalToneMap<Drago, dt::Bilateral>;
}

HALIDE_REGISTER_GENERATOR(Pointwise, dt_globaltonemap)
HALIDE_REGISTER_GENERATOR(PointwiseDetail, dt_globaltonemap_detail)
HALIDE_REGISTER_GENERATOR(DragoToneMap, dt_drago)
HALIDE_REGISTER_GENERATOR(DragoDetail, dt_drago_detail)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
