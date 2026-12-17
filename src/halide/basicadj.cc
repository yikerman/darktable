/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"
#include "reduction.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;

class BasicHistogram : public Generator<BasicHistogram>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int[4]> box{ "box" };
  Output<Buffer<uint32_t, 1>> bins{ "bins" };

  void generate()
  {
    dt::interleaved_rgba(input);
    Var i;
    RDom r(input.dim(0).min() + box[0], box[2] - box[0] + 1,
           input.dim(1).min() + box[1], box[3] - box[1] + 1, 0, 3);
    bins.dim(0).set_min(0);
    const Expr n = bins.dim(0).extent();
    const Expr bin = clamp(saturating_cast<int>(input(r.x, r.y, r.z) * n), 0, n - 1);
    bins(i) = cast<uint32_t>(0);
    bins(bin) += cast<uint32_t>(1);
    bins.update().reorder(r.z, r.x, r.y).unroll(r.z);
    if(get_target().has_gpu_feature())
      dt::schedule_histogram(get_target(), bins, i, r);
    else
    {
      Var stripe;
      RVar yo, yi;
      Func partial = bins.update().split(r.y, yo, yi, 64, TailStrategy::GuardWithIf).rfactor(yo, stripe);
      partial.compute_root().parallel(stripe);
      partial.update().parallel(stripe);
      bins.update().reorder(i, yo);
    }
  }
};

template<typename Luminance>
class BasicAdjustments : public Generator<BasicAdjustments<Luminance>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float> black{ "black" }, scale{ "scale" };
  GeneratorInput<float> compression{ "compression" }, range{ "range" };
  GeneratorInput<float> gamma{ "gamma" }, contrast{ "contrast" }, grey{ "grey" };
  GeneratorInput<float> saturation{ "saturation" }, vibrance{ "vibrance" };
  GeneratorInput<int> method{ "method" };
  Luminance luminance;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  Expr highlights(Expr luma) const
  {
    const Expr t = (luma + (range - 1.f)) * compression / range;
    // log(1+t) loses precision near the shoulder, where the gain tends to one
    const Expr gain = select(abs(t) < .001f, 1.f - .5f * t + t * t / 3.f,
                             log(1.f + select(t <= -1.f, -.999999f, t)) / t);
    return select(compression > 0.f && luma > 0.f, gain, 1.f);
  }

  static Expr sample(Expr value)
  {
    // the 16-bit table includes 1 in its last bin. Higher values use the continuous curve
    return select(value > 1.f, value, floor(clamp(value * 65536.f, 0.f, 65535.f)) / 65536.f);
  }

  void generate()
  {
    Var x, y, c;
    dt::RGB rgb;
    for(int i = 0; i < 3; i++) rgb[i] = (input(x, y, i) - black) * scale;
    const Expr gain = highlights(luminance(rgb));
    for(auto &v : rgb)
    {
      v *= gain;
      v = select(gamma != 1.f && v > 0.f, pow(sample(v), gamma), v);
      v = select(method == 0 && contrast != 1.f && v > 0.f,
                 grey * pow(sample(v) / grey, contrast), v);
    }

    const Expr norm = dt::rgb_norm(rgb, method, luminance(rgb));
    const Expr ratio = select(method != 0 && norm > 0.f, grey * pow(norm / grey, contrast) / norm, 1.f);
    for(auto &v : rgb) v *= ratio;

    const Expr average = (rgb[0] + rgb[1] + rgb[2]) / 3.f;
    Expr distance = 0.f;
    for(const auto &v : rgb) distance += (v - average) * (v - average);
    const Expr amount = saturation + vibrance * (1.f - pow(sqrt(distance), abs(vibrance)));
    for(auto &v : rgb)
      v = select(saturation == 1.f && vibrance == 0.f, v, average + amount * (v - average));

    output(x, y, c) = mux(c, { rgb[0], rgb[1], rgb[2], input(x, y, 3) });
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(BasicAdjustments<dt::LinearLuminance>, dt_basicadj)
HALIDE_REGISTER_GENERATOR(BasicAdjustments<dt::TRCLuminance>, dt_basicadj_trc)
HALIDE_REGISTER_GENERATOR(BasicHistogram, dt_basicadj_histogram)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
