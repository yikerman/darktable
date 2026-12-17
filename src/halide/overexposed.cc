/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "hdr.h"
#include "pointwise.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;

struct HDR
{
  GeneratorInput<int> transfer{ "transfer" };

  dt::RGB operator()(const dt::RGB &signal, Var, Var) const
  {
    return dt::decode_hdr(signal, transfer);
  }
};

struct TRC
{
  GeneratorInput<Buffer<float, 1>[3]> luts{ "luts" };
  GeneratorInput<float[9]> coeff{ "coeff" };

  dt::RGB operator()(const dt::RGB &signal, Var, Var) const
  {
    return dt::apply_trc(signal, luts, coeff);
  }
};

// LittleCMS supplies separate linear Rec2020 measurements for a nonmatrix output
struct Scope
{
  GeneratorInput<Buffer<float, 3>> signal{ "signal" };

  dt::RGB operator()(const dt::RGB &, Var x, Var y)
  {
    dt::interleaved_rgba(signal);
    return { signal(x, y, 0), signal(x, y, 1), signal(x, y, 2) };
  }
};

template<typename Decode>
class Overexposed : public Generator<Overexposed<Decode>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<float[3]> weights{ "weights" };
  GeneratorInput<float> lower{ "lower" }, upper{ "upper" }, upper_luminance{ "upper_luminance" };
  GeneratorInput<float[4]> highlight{ "highlight" }, shadow{ "shadow" };
  GeneratorInput<int> mode{ "mode" }, mask{ "mask" };
  Decode decode;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const dt::RGB light = decode({ input(x, y, 0), input(x, y, 1), input(x, y, 2) }, x, y);
    const Expr luminance = dt::luminance(light, weights);
    const Expr peak = max(light[0], light[1], light[2]);
    const Expr channels = select(peak >= upper_luminance, 1, peak <= lower, -1, 0);
    const Expr brightness = select(luminance >= upper_luminance, 1, luminance <= lower, -1, 0);
    Expr saturation = 0.f;
    for(const auto &v : light)
    {
      const Expr delta = v - luminance;
      saturation = max(saturation, sqrt(delta * delta / (luminance * luminance + v * v)));
    }

    // saturation-only display leaves luminance clipping unmarked
    const Expr marker = select(mode == 1, channels, mode == 2, brightness,
                               brightness != 0, select(mode == 0, brightness, 0),
                               saturation > upper, 1, channels);
    const Expr high = mux(c, { highlight[0], highlight[1], highlight[2], highlight[3] });
    const Expr low = mux(c, { shadow[0], shadow[1], shadow[2], shadow[3] });
    const Expr value = input(x, y, c);
    output(x, y, c) = select(mask != 0 && c == 3, value, marker > 0, high, marker < 0, low, value);
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(Overexposed<HDR>, dt_overexposed)
HALIDE_REGISTER_GENERATOR(Overexposed<TRC>, dt_overexposed_trc)
HALIDE_REGISTER_GENERATOR(Overexposed<Scope>, dt_overexposed_scope)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
