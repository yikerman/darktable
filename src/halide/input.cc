/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "color.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

template<typename T>
class Unpack : public Generator<Unpack<T>>
{
public:
  GeneratorInput<Buffer<T, 3>> input{ "input" };
  GeneratorInput<int> srgb{ "srgb" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Expr channels = input.dim(2).extent();
    Expr sample = cast<float>(input(x, y, min(c, channels - 1)));
    if constexpr(!std::is_same_v<T, float>)
    {
      sample /= float(std::numeric_limits<T>::max());
      sample = select(srgb != 0 && c < 3, dt::decode_srgb(sample), sample);
    }
    output(x, y, c) = select(c < channels, sample, 1.f);
    input.dim(0).set_stride(channels);
    input.dim(2).set_min(0).set_stride(1);
    dt::interleaved_rgba(output);
    output.bound(c, 0, 4).reorder(c, x, y).unroll(c);
    const Target target = this->get_target();
    if(target.has_gpu_feature())
    {
      Var xi, yi;
      output.gpu_tile(x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
    else output.vectorize(x, target.natural_vector_size<float>(), TailStrategy::GuardWithIf).parallel(y);
  }
};
}

HALIDE_REGISTER_GENERATOR(Unpack<float>, dt_unpack_f32)
HALIDE_REGISTER_GENERATOR(Unpack<uint8_t>, dt_unpack_u8)
HALIDE_REGISTER_GENERATOR(Unpack<uint16_t>, dt_unpack_u16)
