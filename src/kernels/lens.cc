/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "curves.h"
#include "plane.h"
#include "pointwise.h"
#include "warp.h"

namespace
{
using namespace Halide;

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

Expr
_plane (Expr c, Expr geometry_only)
{
  return select (geometry_only != 0 || c == 3, 1, clamp (c, 0, 2));
}

template <typename Image>
Expr
_sample (const Image &input, Expr x, Expr y, Expr c, Expr extend, Expr width,
         Expr lanczos)
{
  const Expr sx = clamp (x, cast<float> (input.dim (0).min ()),
                         cast<float> (input.dim (0).max ()));
  const Expr sy = clamp (y, cast<float> (input.dim (1).min ()),
                         cast<float> (input.dim (1).max ()));
  const Expr v = dt::warp (input, select (extend, sx, x),
                           select (extend, sy, y), c, width, lanczos);
  return select (input.dim (2).extent () == 1, clamp (v, 0.f, 1.f), v);
}

Expr
_manual_gain (const auto &spline, Expr dx, Expr dy, Expr radius_scale,
              Expr strength)
{
  const Expr radius = hypot (dx, dy) * radius_scale;
  return max (0.f, strength * dt::interpolate_lut (spline, radius));
}

class LensGain : public Generator<LensGain>
{
public:
  Input<Buffer<float, 1>> spline{ "spline" };
  Input<float> cx{ "cx" }, cy{ "cy" }, radius_scale{ "radius_scale" },
      strength{ "strength" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    output (x, y, c)
        = _manual_gain (spline, x - cx, y - cy, radius_scale, strength);
    dt::schedule_plane (get_target (), output, x, y, c);
  }
};

class LensManual : public Generator<LensManual>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<Buffer<float, 1>> spline{ "spline" };
  Input<float> cx{ "cx" }, cy{ "cy" }, radius_scale{ "radius_scale" },
      strength{ "strength" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr gain
        = _manual_gain (spline, x - cx, y - cy, radius_scale, strength);
    const Expr value = input (x, y, c);
    output (x, y, c) = select (c == 3, value, (1.f + gain) * value);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class LensfunVignette : public Generator<LensfunVignette>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, grid{ "grid" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    dt::interleaved_rgba (grid);
    const Expr gain = grid (x, y, c);
    output (x, y, c) = input (x, y, c) * select (c == 3, 1.f, gain);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

class LensfunWarp : public Generator<LensfunWarp>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, grid{ "grid" };
  Input<int> geometry_only{ "geometry_only" }, extend{ "extend" },
      width{ "width" }, lanczos{ "lanczos" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    grid.dim (0).set_stride (6);
    grid.dim (2).set_bounds (0, 6).set_stride (1);
    const Expr plane = _plane (c, geometry_only);
    const Expr sx = grid (x, y, 2 * plane);
    const Expr sy = grid (x, y, 2 * plane + 1);
    const Expr valid = is_finite (sx) && is_finite (sy);
    const Expr value
        = _sample (input, sx, sy, c, extend != 0, width, lanczos != 0);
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
    const Expr pixel = input (x, y, c);
    output (x, y, c) = select (c == 3, pixel, pixel / max (1e-4f, divisor));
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
  Input<int> geometry_only{ "geometry_only" }, extend{ "extend" },
      width{ "width" }, lanczos{ "lanczos" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr dx = (x - cx) * inv_scale, dy = (y - cy) * inv_scale;
    const Expr radius = hypot (dx, dy) * radius_scale;
    const Expr plane = _plane (c, geometry_only);
    const Expr dr = _spline (knots, factors,
                             plane * (factors.dim (0).extent () / 3), radius);
    const Expr sx = fma (dr, dx, cx), sy = fma (dr, dy, cy);
    output (x, y, c)
        = _sample (input, sx, sy, c, extend != 0, width, lanczos != 0);
    dt::schedule_warp (get_target (), input, output, x, y, c, width,
                       lanczos != 0);
  }
};
}

HALIDE_REGISTER_GENERATOR (LensManual, dt_lens_manual)
HALIDE_REGISTER_GENERATOR (LensGain, dt_lens_gain)
HALIDE_REGISTER_GENERATOR (LensfunVignette, dt_lensfun_vignette)
HALIDE_REGISTER_GENERATOR (LensfunWarp, dt_lensfun_warp)
HALIDE_REGISTER_GENERATOR (LensMetadataVignette, dt_lens_metadata_vignette)
HALIDE_REGISTER_GENERATOR (LensMetadataWarp, dt_lens_metadata_warp)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
