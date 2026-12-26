/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

namespace
{
using namespace Halide;

// infinity is light that was too bright for a half float, so it becomes the
// largest one. Halide takes for granted that no value exceeds it, and would
// drop a comparison of the values
Expr
_from_half (const Expr &code)
{
  const Expr size = code & 0x7fff;
  const Expr bounded = min (size, 0x7bff) | (code & 0x8000);
  return select (size > 0x7c00, 0.f,
                 cast<float> (reinterpret (Float (16), bounded)));
}

template <typename T, bool Half = false>
class Unpack : public Generator<Unpack<T, Half>>
{
public:
  GeneratorInput<Buffer<T, 3>> input{ "input" };
  GeneratorInput<float> scale{ "scale" };
  GeneratorInput<int> associated{ "associated" }, invert{ "invert" },
      lab{ "lab" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr channels = input.dim (2).extent ();
    auto read = [&] (Expr index)
      {
        const Expr v = input (x, y, min (channels - 1, index));
        return (Half ? _from_half (v) : cast<float> (v)) * scale;
      };
    const Expr alpha = select ((channels & 1) == 0, read (channels - 1), 1.f);
    const Expr v = read (select (channels <= 2, 0, min (c, 2)));
    Expr color
        = select (associated != 0, select (alpha > 0.f, v / alpha, 0.f), v);
    color = select (invert != 0, 1.f - color, color);
    if constexpr (std::is_integral_v<T> && !Half)
      {
        // CIELAB chroma is signed. ICCLAB uses offset binary and a different
        // 16-bit L* scale.
        const Expr chroma
            = color * (sizeof (T) == 2 ? 65535.f / 256.f : 255.f);
        const Expr ab
            = chroma - select (lab == 2, 128.f, chroma >= 128.f, 256.f, 0.f);
        const Expr L = color
                       * select (lab == 2 && sizeof (T) == 2,
                                 100.f * 65535 / 65280, 100.f);
        color = select (lab != 0, select (c == 0, L, ab), color);
      }
    output (x, y, c) = select (c == 3, alpha, color);
    input.dim (0).set_stride (Expr ());
    input.dim (2).set_min (0);
    dt::interleaved_rgba (output);
    output.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    const Target target = this->get_target ();
    if (target.has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      output
          .vectorize (x, target.natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
  }
};

using UnpackHalf = Unpack<uint16_t, true>;

class HalfPlane : public Generator<HalfPlane>
{
public:
  Input<Buffer<uint16_t, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = _from_half (input (x, y, c));
    input.dim (2).set_bounds (0, 1).set_stride (1);
    output.dim (2).set_bounds (0, 1).set_stride (1);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      output
          .vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
  }
};

// changes rows of any samples in place
class BoundSamples : public Generator<BoundSamples>
{
public:
  Output<Buffer<float, 2>> output{ "output" };

  void
  generate ()
  {
    Var i, y;
    output (i, y) = undef<float> ();
    const Expr value = output (i, y);
    output (i, y) = select (is_nan (value), 0.f, clamp (value, -1e9f, 1e9f));
    output.update ()
        .vectorize (i, get_target ().natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
  }
};

class RGBE : public Generator<RGBE>
{
public:
  Input<Buffer<uint8_t, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr e = cast<int> (input (x, y, 3));
    const Expr value
        = cast<float> (input (x, y, c)) * pow (2.f, cast<float> (e - 136));
    output (x, y, c) = select (c == 3, 1.f, e == 0, 0.f, value);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (UnpackHalf, dt_unpack_f16)
HALIDE_REGISTER_GENERATOR (HalfPlane, dt_unpack_f16_plane)
HALIDE_REGISTER_GENERATOR (BoundSamples, dt_bound_samples)
HALIDE_REGISTER_GENERATOR (Unpack<float>, dt_unpack_f32)
HALIDE_REGISTER_GENERATOR (Unpack<uint8_t>, dt_unpack_u8)
HALIDE_REGISTER_GENERATOR (Unpack<uint16_t>, dt_unpack_u16)
HALIDE_REGISTER_GENERATOR (RGBE, dt_unpack_rgbe)
