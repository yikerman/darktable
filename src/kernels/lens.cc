/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "pointwise.h"
#include "warp.h"

namespace
{
using namespace Halide;

template <typename Grid>
Expr
_grid (const Grid &grid, Expr step, Expr x, Expr y, Expr c)
{
  const Expr i
      = clamp (x / step, grid.dim (0).min (), grid.dim (0).max () - 1);
  const Expr j
      = clamp (y / step, grid.dim (1).min (), grid.dim (1).max () - 1);
  const Expr tx = cast<float> (x - i * step) / step;
  const Expr ty = cast<float> (y - j * step) / step;
  const Expr a = grid (i, j, c), b = grid (i + 1, j, c);
  const Expr left = fma (grid (i, j + 1, c) - a, ty, a);
  const Expr right = fma (grid (i + 1, j + 1, c) - b, ty, b);
  // a full resolution grid can contain unmappable points. Never mix them into
  // neighbors
  return select (step == 1, a, fma (right - left, tx, left));
}

template <typename Knots, typename Values>
Expr
_spline (const Knots &knots, const Values &values, Expr offset, Expr x)
{
  const Expr n = knots.dim (0).extent ();
  RDom i (1, n - 1);
  const Expr upper
      = minimum (select (x >= knots (i - 1) && x <= knots (i), i, n));
  const Expr hi = clamp (upper, 0, n - 1), lo = max (hi - 1, 0);
  const Expr a = values (offset + lo), b = values (offset + hi);
  const Expr slope = (b - a) / (knots (hi) - knots (lo));
  return select (x < knots (0), values (offset), upper >= n,
                 values (offset + n - 1), fma (x - knots (lo), slope, a));
}

template <typename Image>
Expr
_sample (const Image &input, Expr x, Expr y, Expr c, Expr width, Expr lanczos,
         Expr extend)
{
  const Expr sx = clamp (x, cast<float> (input.dim (0).min ()),
                         cast<float> (input.dim (0).max ()));
  const Expr sy = clamp (y, cast<float> (input.dim (1).min ()),
                         cast<float> (input.dim (1).max ()));
  const Expr v = dt::warp (input, select (extend, sx, x),
                           select (extend, sy, y), c, width, lanczos);
  return select (input.dim (2).extent () == 1, clamp (v, 0.f, 1.f), v);
}

class LensManual : public Generator<LensManual>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> spline{ "spline" };
  Input<float> cx{ "cx" }, cy{ "cy" }, radius_scale{ "radius_scale" },
      strength{ "strength" };
  Input<int> display{ "display" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr dx = x - cx, dy = y - cy;
    const Expr radius = hypot (dx, dy) * radius_scale;
    const Expr gain
        = max (0.f, strength * dt::interpolate_lut (spline, radius));
    const Expr value = input (x, y, c);
    output (x, y, c) = select (c == 3, select (display != 0, gain, value),
                               (1.f + gain) * value);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class LensfunVignette : public Generator<LensfunVignette>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, grid{ "grid" };
  Input<int> step{ "step" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::interleaved_rgba (grid);
    const Expr gain = _grid (grid, step, x, y, c);
    output (x, y, c) = input (x, y, c) * select (c == 3, 1.f, gain);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class LensfunWarp : public Generator<LensfunWarp>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, grid{ "grid" };
  Input<int> step{ "step" }, width{ "width" }, lanczos{ "lanczos" },
      check_finite{ "check_finite" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    grid.dim (0).set_stride (6);
    grid.dim (2).set_bounds (0, 6).set_stride (1);
    const Expr mask = input.dim (2).extent () == 1;
    const Expr plane = select (mask || c == 3, 1, clamp (c, 0, 2));
    const Expr sx = _grid (grid, step, x, y, 2 * plane);
    const Expr sy = _grid (grid, step, x, y, 2 * plane + 1);
    const Expr valid = check_finite == 0 || (is_finite (sx) && is_finite (sy));
    const Expr value = _sample (input, sx, sy, c, width, lanczos != 0, !mask);
    output (x, y, c) = select (valid, value, 0.f);
    dt::schedule_warp (get_target (), input, output, x, y, c, width,
                       lanczos != 0);
  }
};

class LensMetadataVignette : public Generator<LensMetadataVignette>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> knots{ "knots" }, factors{ "factors" };
  Input<float> cx{ "cx" }, cy{ "cy" }, radius_scale{ "radius_scale" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr dx = x - cx, dy = y - cy;
    const Expr radius = hypot (dx, dy) * radius_scale;
    const Expr divisor = _spline (knots, factors, 0, radius);
    output (x, y, c) = input (x, y, c) / max (1e-4f, divisor);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class LensMetadataWarp : public Generator<LensMetadataWarp>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> knots{ "knots" }, factors{ "factors" };
  Input<float> cx{ "cx" }, cy{ "cy" }, radius_scale{ "radius_scale" },
      inv_scale{ "inv_scale" };
  Input<int> pass{ "pass" }, width{ "width" }, lanczos{ "lanczos" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr dx = (x - cx) * inv_scale, dy = (y - cy) * inv_scale;
    const Expr radius = hypot (dx, dy) * radius_scale;
    const Expr plane = select (pass != 0 || c == 3, 1, clamp (c, 0, 2));
    const Expr dr = _spline (knots, factors,
                             plane * (factors.dim (0).extent () / 3), radius);
    const Expr sx = fma (dr, dx, cx), sy = fma (dr, dy, cy);
    output (x, y, c)
        = _sample (input, sx, sy, c, width, lanczos != 0, cast<bool> (true));
    dt::schedule_warp (get_target (), input, output, x, y, c, width,
                       lanczos != 0);
  }
};
}

HALIDE_REGISTER_GENERATOR (LensManual, dt_lens_manual)
HALIDE_REGISTER_GENERATOR (LensfunVignette, dt_lensfun_vignette)
HALIDE_REGISTER_GENERATOR (LensfunWarp, dt_lensfun_warp)
HALIDE_REGISTER_GENERATOR (LensMetadataVignette, dt_lens_metadata_vignette)
HALIDE_REGISTER_GENERATOR (LensMetadataWarp, dt_lens_metadata_warp)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
