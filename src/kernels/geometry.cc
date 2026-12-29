/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "geometry.h"
#include "warp.h"

namespace
{
using namespace Halide;

// inverse of LibRaw/src/preprocessing/raw2image.cpp:109-138
class FujiMosaic : public Generator<FujiMosaic>
{
public:
  Input<Buffer<uint16_t, 3>> input{ "input" };
  Input<int> rows{ "rows" }, pivot{ "pivot" };
  Output<Buffer<uint16_t, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr u = x - y + pivot, v = x + y - pivot;
    const Func samples
        = BoundaryConditions::constant_exterior (input, cast<uint16_t> (0));
    output (x, y, c)
        = samples (input.dim (0).min () + select (rows != 0, u / 2, u),
                   input.dim (1).min () + select (rows != 0, v, v / 2), c);
    dt::schedule_geometry (get_target (), input, output, x, y, c);
  }
};

class Reorient : public Generator<Reorient>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> transpose{ "transpose" };
  Input<int> x0{ "x0" }, y0{ "y0" }, dx{ "dx" }, dy{ "dy" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // the nearest mirror axis can repeat a sample at the edge of a scaled
    // image
    const Expr u = x - output.dim (0).min (), v = y - output.dim (1).min ();
    const Expr i = select (transpose != 0, v, u),
               j = select (transpose != 0, u, v);
    const Expr sx = input.dim (0).min () + x0 + dx * i;
    const Expr sy = input.dim (1).min () + y0 + dy * j;
    output (x, y, c)
        = input (clamp (sx, input.dim (0).min (), input.dim (0).max ()),
                 clamp (sy, input.dim (1).min (), input.dim (1).max ()), c);

    dt::schedule_geometry (get_target (), input, output, x, y, c);
  }
};

class Borders : public Generator<Borders>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> left{ "left" }, top{ "top" }, width{ "width" },
      height{ "height" };
  Input<int> src_x{ "src_x" }, src_y{ "src_y" };
  Input<int> gap{ "gap" }, outer{ "outer" }, right{ "right" },
      bottom{ "bottom" };
  Input<float[3]> color{ "color" }, frame{ "frame" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr u = x - left, v = y - top;
    const Expr image = u >= 0 && u < width && v >= 0 && v < height;
    const Expr inner
        = u >= -gap && u < width + gap && v >= -gap && v < height + gap;
    const Expr ring
        = u >= -outer && x < right && v >= -outer && y < bottom && !inner;
    const Expr border = mux (c, { color[0], color[1], color[2], 1.f });
    const Expr line = mux (c, { frame[0], frame[1], frame[2], 1.f });
    // a tile in the padding can have no visible source pixels
    const Expr sx = src_x
                    + clamp (u, input.dim (0).min () - src_x,
                             input.dim (0).max () - src_x);
    const Expr sy = src_y
                    + clamp (v, input.dim (1).min () - src_y,
                             input.dim (1).max () - src_y);
    output (x, y, c)
        = select (image, input (sx, sy, c), output.dim (2).extent () == 1, 0.f,
                  ring, line, border);
    dt::schedule_geometry (get_target (), input, output, x, y, c);
  }
};

template <typename T> class CopyWindow : public Generator<CopyWindow<T>>
{
public:
  GeneratorInput<Buffer<T, 3>> input{ "input" };
  GeneratorInput<int> dx{ "dx" }, dy{ "dy" };
  GeneratorOutput<Buffer<T, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func source
        = BoundaryConditions::constant_exterior (input, cast<T> (0));
    output (x, y, c) = source (x + dx, y + dy, c);
    dt::schedule_geometry (this->get_target (), input, output, x, y, c);
  }
};

class Projective : public Generator<Projective>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<float[9]> inverse{ "inverse" };
  Input<float> cx{ "cx" }, cy{ "cy" }, scale{ "scale" };
  Input<int> width{ "width" }, lanczos{ "lanczos" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr u = (x + cx) / scale, v = (y + cy) / scale;
    const Expr value = dt::warp_projective (input, inverse, u, v, c, width,
                                            lanczos != 0, scale, 0.f, 0.f);
    output (x, y, c) = select (input.dim (2).extent () == 1,
                               clamp (value, 0.f, 1.f), value);
    dt::schedule_warp (get_target (), input, output, x, y, c, width,
                       lanczos != 0);
  }
};

template <bool Gamma> class Resample : public Generator<Resample<Gamma>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  GeneratorInput<int> src_x{ "src_x" }, src_y{ "src_y" };
  GeneratorInput<float> offset_x{ "offset_x" }, offset_y{ "offset_y" };
  GeneratorInput<float> scale{ "scale" };
  GeneratorInput<int> width{ "width" }, lanczos{ "lanczos" }, pitch{ "pitch" };
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  static Expr
  _power (Expr sample, float exponent)
  {
    const Expr value = select (is_nan (sample), -1e6f, max (sample, -1e6f));
    return select (value < 0.f, -1.f, 1.f) * pow (abs (value), exponent);
  }

  Func
  _axis (Expr src, Expr offset)
  {
    // the phase depends on the image grid. Only edge extension uses the
    // available window
    Var k, x;
    const Expr rate = min (1.f, scale);
    // measure the phase on the coarser grid. a rounded division can move an
    // integer tap or perturb the central Lanczos weight
    const Expr center
        = strict_float (select (scale < 1.f, x + .5f + (offset - .5f) * rate,
                                (x + .5f) / scale + offset - .5f));
    const Expr first
        = cast<int> (floor (strict_float ((center - width) / rate))) + 1;
    const Expr distance = fma (-cast<float> (first + k), rate, center);
    Func weight, norm, taps;
    weight (k, x)
        = select (abs (distance) < width,
                  dt::warp_weight (distance, width, lanczos != 0), 0.f);
    RDom r (0, pitch);
    norm (x) = 1.f / sum (weight (r, x));
    taps (k, x) = Tuple (src + first + k, weight (k, x) * norm (x));
    taps.compute_root ().reorder (k, x);
    if (this->get_target ().has_gpu_feature ())
      {
        Var xi;
        taps.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
        norm.compute_at (taps, xi);
      }
    else
      norm.compute_at (taps, x);
    return taps;
  }

  void
  generate ()
  {
    Var x, y, c;
    Func h = _axis (src_x, offset_x), v = _axis (src_y, offset_y);
    RDom i (0, pitch), j (0, pitch);
    const Expr sx
        = clamp (h (i, x)[0], input.dim (0).min (), input.dim (0).max ());
    const Expr sy
        = clamp (v (j, y)[0], input.dim (1).min (), input.dim (1).max ());
    Func source, rows;
    const Expr sample = input (x, y, c);
    source (x, y, c) = Gamma ? _power (sample, 2.4f) : sample;
    rows (x, y, c) = sum (source (sx, y, c) * h (i, x)[1]);
    const Expr value = sum (rows (x, sy, c) * v (j, y)[1]);
    if constexpr (Gamma)
      output (x, y, c) = _power (value, 1.f / 2.4f);
    else
      // negative filter lobes can overshoot. Only mask coverage is bounded
      output (x, y, c) = select (input.dim (2).extent () == 1,
                                 clamp (value, 0.f, 1.f), value);

    rows.compute_root ().reorder (c, x, y);
    if (this->get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        if constexpr (Gamma)
          source.compute_root ().reorder (c, x, y).gpu_tile (
              x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
        rows.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      {
        if constexpr (Gamma)
          source.compute_at (rows, y).reorder (c, x, y);
        rows.parallel (y);
      }
    dt::schedule_geometry (this->get_target (), input, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR (FujiMosaic, dt_fuji_mosaic)
HALIDE_REGISTER_GENERATOR (Reorient, dt_reorient)
HALIDE_REGISTER_GENERATOR (Borders, dt_borders)
HALIDE_REGISTER_GENERATOR (CopyWindow<float>, dt_copy_window)
HALIDE_REGISTER_GENERATOR (CopyWindow<uint16_t>, dt_copy_window_u16)
HALIDE_REGISTER_GENERATOR (Projective, dt_projective)
HALIDE_REGISTER_GENERATOR (Resample<false>, dt_resample)
HALIDE_REGISTER_GENERATOR (Resample<true>, dt_resample_gamma)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
