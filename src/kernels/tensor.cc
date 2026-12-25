/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <Halide.h>

namespace
{
using namespace Halide;

// tensor extents can be arbitrary. imageio's half conversions require RGBA
template <typename From, typename To>
class Convert : public Generator<Convert<From, To>>
{
public:
  GeneratorInput<Buffer<From, 1>> input{ "input" };
  GeneratorOutput<Buffer<To, 1>> output{ "output" };

  void
  generate ()
  {
    Var i;
    if constexpr (std::is_same_v<From, float>)
      output (i) = reinterpret (UInt (16), cast (Float (16), input (i)));
    else
      output (i) = cast<float> (reinterpret (Float (16), input (i)));
    output.vectorize (
        i, this->get_target ().template natural_vector_size<float> (),
        TailStrategy::GuardWithIf);
  }
};

using Pack = Convert<float, uint16_t>;
using Unpack = Convert<uint16_t, float>;
}

HALIDE_REGISTER_GENERATOR (Pack, dt_tensor_pack)
HALIDE_REGISTER_GENERATOR (Unpack, dt_tensor_unpack)
