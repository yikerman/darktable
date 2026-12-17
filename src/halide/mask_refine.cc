/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "../develop/masks/group_internal.h"
#include "gaussian.h"
#include "guided_filter.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

template<typename Input, typename Output>
void _schedule(const Target &target, Input &input, Output &output, Var x, Var y, Var c)
{
  input.dim(2).set_bounds(0, 1).set_stride(1);
  output.dim(2).set_bounds(0, 1).set_stride(1);
  output.bound(c, 0, 1).reorder(c, x, y).unroll(c);
  if(target.has_gpu_feature())
  {
    Var xi, yi;
    output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
  }
  else
    output.vectorize(x, target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
}

class Combine : public Generator<Combine>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, member{ "member" };
  Input<int> operation{ "operation" };
  Input<float> opacity{ "opacity" };
  Input<int> invert{ "invert" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr a = input(x, y, c), value = member(x, y, c);
    const Expr b = opacity * select(invert != 0, 1.f - value, value);
    const Expr common = a > 0.f && b > 0.f;
    output(x, y, c) = select(operation == DT_MASKS_COMBINE_MAXIMUM, max(a, b),
                             operation == DT_MASKS_COMBINE_MINIMUM, max(0.f, min(a, b)),
                             operation == DT_MASKS_COMBINE_DIFFERENCE, select(common, a * (1.f - b), a),
                             operation == DT_MASKS_COMBINE_SUM, min(1.f, a + b),
                             operation == DT_MASKS_COMBINE_EXCLUSION,
                               select(common, max((1.f - a) * b, a * (1.f - b)), max(a, b)),
                             operation == DT_MASKS_COMBINE_PRODUCT, a * b,
                             operation == DT_MASKS_COMBINE_SCREEN, a + b - a * b,
                             b);
    member.dim(2).set_bounds(0, 1).set_stride(1);
    _schedule(get_target(), input, output, x, y, c);
  }
};

class Tone : public Generator<Tone>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float> contrast{ "contrast" }, brightness{ "brightness" }, opacity{ "opacity" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr value = input(x, y, c);
    const Expr offset = 2.f * value / opacity - 1.f + brightness;
    constexpr float epsilon = 16.f * FLT_EPSILON;
    const Expr u = select(brightness >= 1.f, select(value <= epsilon, -1.f, 1.f),
                          brightness <= -1.f, select(value >= 1.f - epsilon, 1.f, -1.f),
                          clamp(offset / (1.f - abs(brightness)), -1.f, 1.f));
    const Expr v = .5f * (u * contrast / (1.f + (contrast - 1.f) * abs(u))) + .5f;
    output(x, y, c) = select(v > 1e-6f, min(v, 1.f) * opacity, 0.f);
    _schedule(get_target(), input, output, x, y, c);
  }
};

class Blur : public Generator<Blur>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Gaussian gaussian;
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    Func signal;
    signal(x, y, c) = input(x, y, c);
    const auto coverage = [](Expr value, Expr) { return clamp(value, 0.f, 1.f); };
    const Func filtered = gaussian.blur(get_target(), input, signal, 1, coverage);
    output(x, y, c) = filtered(x, y, c);
    _schedule(get_target(), input, output, x, y, c);
  }
};

class Feather : public Generator<Feather>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, image{ "image" };
  Input<int> radius{ "radius" };
  Input<float> epsilon{ "epsilon" }, weight{ "weight" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    Func guide, signal;
    guide(x, y, c) = image(x, y, c);
    signal(x, y) = input(x, y, 0);
    // crop the guide implicitly by computing all box means on the mask grid
    const Func filtered = dt::guided_filter(get_target(), input, guide, signal, radius, epsilon, weight, 0.f, 1.f);
    output(x, y, c) = filtered(x, y);
    dt::interleaved_rgba(image);
    _schedule(get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Combine, dt_mask_combine)
HALIDE_REGISTER_GENERATOR(Tone, dt_mask_tone)
HALIDE_REGISTER_GENERATOR(Blur, dt_mask_blur)
HALIDE_REGISTER_GENERATOR(Feather, dt_mask_feather)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
