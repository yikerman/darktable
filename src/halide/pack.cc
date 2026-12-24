/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "noise.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
template<typename T> class Pack : public Generator<Pack<T>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{"input"};
  GeneratorInput<int> dither{"dither"}, ink{"ink"};
  GeneratorOutput<Buffer<T, 3>> output{"output"};

  void generate()
  {
    Var x, y, c;
    const Expr sample = input(x, y, c);
    const Expr value = select(is_nan(sample), 0.f, clamp(sample, 0.f, 1.f));
    const Expr noise = select(dither != 0 && (ink != 0 || c < 3) && value > 0.f && value < 1.f,
                              dt::tea_noise(x, y), 0.f);
    const Expr code = value * float(std::numeric_limits<T>::max()) + noise;
    output(x, y, c) = saturating_cast<T>(floor(code + .5f));
    dt::schedule_rgba(this->get_target(), input, output, x, y, c);
  }
};
}
HALIDE_REGISTER_GENERATOR(Pack<uint8_t>, dt_pack_u8)
HALIDE_REGISTER_GENERATOR(Pack<uint16_t>, dt_pack_u16)
