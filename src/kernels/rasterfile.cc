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

class Import : public Generator<Import>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> mode{ "mode" }, store_pfm{ "store_pfm" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Expr value = 0.f;
    for (int i = 0; i < 3; ++i)
      {
        const Expr sample = input (x, y, i);
        value = max (value, select ((mode & (1 << i)) != 0 && !is_nan (sample),
                                    sample, 0.f));
      }
    value = min (value, 1.f);
    // the sidecar rounds a float import to 16-bit gray
    // (common/dtdata.c:175-179)
    output (x, y, c)
        = select (store_pfm != 0,
                  floor (value * 65535.f + .5f) * (1.f / 65535.f), value);
    dt::interleaved_rgba (input);
    output.dim (2).set_bounds (0, 1).set_stride (1);
    dt::schedule_channels (get_target (), output, x, y, c, 1);
  }
};

class Fit : public Generator<Fit>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::ModelGrid frame;
  Input<int> left{ "left" }, top{ "top" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c)
        = dt::resize_grid (input, input, frame) (x - left, y - top, c);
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

HALIDE_REGISTER_GENERATOR (Import, dt_rasterfile_import)
HALIDE_REGISTER_GENERATOR (Fit, dt_rasterfile_fit)
HALIDE_REGISTER_GENERATOR (Display<true>, dt_rasterfile_raw)
HALIDE_REGISTER_GENERATOR (Display<false>, dt_rasterfile_rgb)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
