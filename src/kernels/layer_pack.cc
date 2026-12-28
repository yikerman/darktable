/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "geometry.h"

#include <limits>
#include <type_traits>

namespace
{
using namespace Halide;

// EXR stores associated RGB, XCF stores straight RGB. A separate mask stays
// linear.
template <typename T, bool Half = false>
class Layer : public Generator<Layer<T, Half>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<int> associate{ "associate" };
  GeneratorOutput<Buffer<T, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr last = input.dim (2).extent () - 1;
    const Expr sample = input (x, y, min (c, last));
    const Expr value
        = select (last == 0 && c == 3, 1.f, associate != 0 && c < last,
                  sample * input (x, y, last), sample);
    if constexpr (Half)
      output (x, y, c) = reinterpret (UInt (16), cast (Float (16), value));
    else if constexpr (std::is_same_v<T, float>)
      output (x, y, c) = value;
    else
      output (x, y, c) = cast<T> (floor (
          clamp (value, 0.f, 1.f) * float (std::numeric_limits<T>::max ())
          + .5f));
    input.dim (0).set_stride (input.dim (2).extent ());
    input.dim (2).set_min (0).set_stride (1);
    dt::schedule_interleaved (this->get_target (), output, x, y, c);
  }
};
using HalfLayer = Layer<std::uint16_t, true>;
}

HALIDE_REGISTER_GENERATOR (HalfLayer, dt_layer_f16)
HALIDE_REGISTER_GENERATOR (Layer<float>, dt_layer_f32)
HALIDE_REGISTER_GENERATOR (Layer<std::uint8_t>, dt_layer_u8)
HALIDE_REGISTER_GENERATOR (Layer<std::uint16_t>, dt_layer_u16)
