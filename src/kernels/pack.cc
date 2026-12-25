/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "hdr.h"
#include "noise.h"
#include "pointwise.h"

namespace
{
using namespace Halide;
template <typename T> class Pack : public Generator<Pack<T>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<int> dither{ "dither" }, ink{ "ink" }, maximum{ "maximum" };
  GeneratorOutput<Buffer<T, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr sample = input (x, y, c);
    const Expr value = select (is_nan (sample), 0.f, clamp (sample, 0.f, 1.f));
    const Expr noise = select (dither != 0 && (ink != 0 || c < 3)
                                   && value > 0.f && value < 1.f,
                               dt::tea_noise (x, y), 0.f);
    const Expr code = floor (value * maximum + noise + .5f);
    output (x, y, c) = cast<T> (clamp (code, 0.f, cast<float> (maximum)));
    dt::schedule_rgba (this->get_target (), input, output, x, y, c);
  }
};

// PPM requires big-endian samples. PFM rows start at the bottom.
template <typename T> class Netpbm : public Generator<Netpbm<T>>
{
public:
  GeneratorInput<Buffer<T, 3>> input{ "input" };
  GeneratorInput<int> swap{ "swap" };
  GeneratorOutput<Buffer<T, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr sx = input.dim (0).min () + x;
    if constexpr (std::is_same_v<T, float>)
      output (x, y, c) = input (sx, input.dim (1).max () - y, c);
    else
      {
        const Expr v = input (sx, input.dim (1).min () + y, c);
        output (x, y, c) = select (swap != 0, (v << 8) | (v >> 8), v);
      }
    dt::interleaved_rgba (input);
    output.dim (0).set_stride (3);
    output.dim (2).set_bounds (0, 3).set_stride (1);
    output.bound (c, 0, 3).reorder (c, x, y).unroll (c);
    if (this->get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      output.parallel (y);
  }
};

// content light levels refer to the emitted PQ codes, excluding the alpha
// channel
template <typename T> class PqLight : public Generator<PqLight<T>>
{
public:
  GeneratorInput<Buffer<T, 3>> input{ "input" };
  GeneratorInput<float> maximum{ "maximum" };
  GeneratorOutput<Buffer<float, 1>> output{ "output" };

  void
  generate ()
  {
    Var y, c;
    dt::interleaved_rgba (input);
    RDom x (input.dim (0).min (), input.dim (0).extent ());
    const Expr value
        = cast<float> (max (input (x, y, 0), input (x, y, 1), input (x, y, 2)))
          / maximum;
    const Expr nits = dt::decode_hdr ({ value, value, value }, DT_HDR_PQ)[0]
                      * DT_HDR_REFERENCE_WHITE_NITS;
    Func row, total;
    row (y) = Tuple (0.f, 0.f);
    row (y) = Tuple (max (row (y)[0], nits), row (y)[1] + nits);
    RDom lines (input.dim (1).min (), input.dim (1).extent ());
    total () = Tuple (0.f, 0.f);
    total () = Tuple (max (total ()[0], row (lines)[0]),
                      total ()[1] + row (lines)[1]);
    const Expr count = input.dim (0).extent () * input.dim (1).extent ();
    output (c) = select (c == 0, total ()[0], total ()[1] / count);
    output.dim (0).set_bounds (0, 2);
    output.bound (c, 0, 2).unroll (c);
    row.compute_root ();
    total.compute_root ();
    if (this->get_target ().has_gpu_feature ())
      {
        Var yi;
        row.gpu_tile (y, yi, 64, TailStrategy::GuardWithIf);
        row.update ().gpu_tile (y, yi, 64, TailStrategy::GuardWithIf);
        total.gpu_single_thread ();
        total.update ().gpu_single_thread ();
        output.gpu_single_thread ();
      }
    else
      {
        row.parallel (y);
        row.update ().parallel (y);
      }
  }
};
}
HALIDE_REGISTER_GENERATOR (Netpbm<uint16_t>, dt_ppm_rgb)
HALIDE_REGISTER_GENERATOR (Netpbm<float>, dt_pfm_rgb)
HALIDE_REGISTER_GENERATOR (PqLight<uint8_t>, dt_pq_light_u8)
HALIDE_REGISTER_GENERATOR (PqLight<uint16_t>, dt_pq_light_u16)
HALIDE_REGISTER_GENERATOR (PqLight<float>, dt_pq_light_f32)
HALIDE_REGISTER_GENERATOR (Pack<uint8_t>, dt_pack_u8)
HALIDE_REGISTER_GENERATOR (Pack<uint16_t>, dt_pack_u16)
