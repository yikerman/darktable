/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "box.h"
#include "model_grid.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

template <int Bits> class Import : public Generator<Import<Bits>>
{
public:
  using Sample = std::conditional_t<Bits == 32, float, uint8_t>;
  GeneratorInput<Buffer<Sample, 3>> input{ "input" };
  GeneratorInput<int> mode{ "mode" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    constexpr int stride = Bits == 16 ? 6 : 3;
    input.dim (0).set_stride (stride);
    input.dim (2).set_bounds (0, stride).set_stride (1);
    Expr value = 0.f;
    for (int i = 0; i < 3; i++)
      {
        Expr sample;
        if constexpr (Bits == 16)
          sample = (256.f * input (x, y, 2 * i) + input (x, y, 2 * i + 1))
                   * (1.f / 65535.f);
        else if constexpr (Bits == 8)
          sample = input (x, y, i) * (1.f / 255.f);
        else
          sample = input (x, y, i);
        value = max (value, select ((mode & (1 << i)) != 0, sample, 0.f));
      }
    output (x, y, c) = min (value, 1.f);

    // the file decoder and the hash of its immutable result both run on the
    // host
    const Target device_target = this->get_target ();
    output.dim (2).set_bounds (0, 1).set_stride (1);
    output.bound (c, 0, 1)
        .unroll (c)
        .vectorize (x, device_target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
  }
};

class Fit : public Generator<Fit>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c) = dt::resize_grid (input, input, output) (x, y, c);
    input.dim (2).set_bounds (0, 1).set_stride (1);
    output.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_channels (get_target (), output, x, y, c, 1);
  }
};

template <bool Raw> class Display : public Generator<Display<Raw>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" }, mask{ "mask" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Target device_target = this->get_target ();
    mask.dim (2).set_bounds (0, 1).set_stride (1);
    Func source = input;
    if constexpr (Raw)
      {
        input.dim (2).set_bounds (0, 1).set_stride (1);
        // suppress the CFA pattern before extracting the display window
        source = dt::box_mean (device_target, input, source, 3, 1, 2);
      }
    const Func image = BoundaryConditions::constant_exterior (
        source, 0.f,
        { { input.dim (0).min (), input.dim (0).extent () },
          { input.dim (1).min (), input.dim (1).extent () } });
    const Expr level
        = Raw ? image (x, y, 0)
              : .33f * (image (x, y, 0) + image (x, y, 1) + image (x, y, 2));
    const Expr preview
        = .2f * sqrt (clamp (level, 0.f, .25f)) + mask (x, y, 0);
    if constexpr (Raw)
      {
        output (x, y, c) = preview;
        output.dim (2).set_bounds (0, 1).set_stride (1);
        dt::schedule_channels (device_target, output, x, y, c, 1);
      }
    else
      {
        output (x, y, c) = select (c == 3, image (x, y, 3), preview);
        dt::schedule_rgba (device_target, input, output, x, y, c);
      }
  }
};
}

HALIDE_REGISTER_GENERATOR (Import<8>, dt_rasterfile_png8)
HALIDE_REGISTER_GENERATOR (Import<16>, dt_rasterfile_png16)
HALIDE_REGISTER_GENERATOR (Import<32>, dt_rasterfile_pfm)
HALIDE_REGISTER_GENERATOR (Fit, dt_rasterfile_fit)
HALIDE_REGISTER_GENERATOR (Display<true>, dt_rasterfile_raw)
HALIDE_REGISTER_GENERATOR (Display<false>, dt_rasterfile_rgb)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
