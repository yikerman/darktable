/*
    This file is part of darktable,
    Copyright (C) 2025-2026 darktable developers.

    Capture sharpening based on Ingo Weyrich's algorithm for RawTherapee.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cfa.h"
#include "pointwise.h"

#include <array>
#include <type_traits>

namespace
{
using namespace Halide;

constexpr float minimum_y = .001f;

template <typename Stage>
static void
_schedule (const Target &target, Stage stage, Var x, Var y)
{
  if (target.has_gpu_feature ())
    {
      Var xi, yi;
      stage.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
    }
  else
    stage
        .vectorize (x, target.natural_vector_size<float> (),
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

template <typename Image>
static void
_sensor_layout (Image &image, Expr filters)
{
  const Expr channels = select (filters == 0, 4, 1);
  image.dim (0).set_stride (channels);
  image.dim (2).set_bounds (0, channels).set_stride (1);
}

static Expr
_ratio (Expr a, Expr b, Expr valid)
{
  const Expr low = min (a, b), high = max (a, b);
  return select (valid && low > .005f && high > .01f, high / max (low, .005f),
                 1.f);
}

static Expr
_bayer_ratio (Func raw, Expr x, Expr y)
{
  const Expr center = raw (x, y);
  const Expr clear
      = max (raw (x - 1, y - 1), raw (x + 1, y - 1), raw (x + 1, y + 1)) < .9f;
  const auto diagonal = [&] (int dx)
    {
      const Expr other = raw (x + dx, y + 1);
      const Expr near = max (raw (x + 2 * dx, y), center,
                             raw (x + 2 * dx, y + 2), raw (x, y + 2))
                        < .9f;
      return _ratio (center, other, select (center >= other, clear, near));
    };
  return max (diagonal (-1), diagonal (1));
}

static Expr
_xtrans_ratio (Func raw, Expr x, Expr y)
{
  const auto at = [&] (int i, int j) { return raw (x + i, y + j); };
  const Expr center = at (0, 0), a = at (1, 1), b = at (2, 1), c = at (1, 2),
             d = at (2, 2);
  const Expr clear = max (center, at (-1, -1), at (1, -1)) < .9f;
  const Expr left = max (at (-2, 1), at (-1, 1), at (-2, 2)) < .9f;
  const Expr square = max (a, b, c, d) < .9f;
  const Expr below_left = max (at (0, 3), at (-1, 4), at (1, 4)) < .9f;
  const Expr below_right = max (at (3, 3), at (2, 4), at (4, 4)) < .9f;
  return max (_ratio (center, at (-1, 1), clear && left),
              _ratio (center, a, clear && square), _ratio (a, d, square),
              _ratio (b, c, square),
              _ratio (c, at (0, 3), square && below_left),
              _ratio (d, at (3, 3), square && below_right));
}

class CaptureRadius : public Generator<CaptureRadius>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  dt::Sensor sensor;
  Input<float[3]> wb{ "wb" };
  Input<int> left{ "left" }, top{ "top" }, width{ "width" },
      height{ "height" };
  Input<int> sgx{ "sgx" }, sgy{ "sgy" };
  Output<Buffer<float, 0>> radius{ "radius" };

  void
  generate ()
  {
    Var x, y;
    Func raw, column;
    _sensor_layout (input, sensor.filters);
    const Func src = BoundaryConditions::repeat_edge (input);
    const Expr gain = mux (sensor.color (x, y), { wb[0], wb[1], wb[2], 1.f });
    raw (x, y) = src (x, y, 0) * gain;

    // X-Trans starts eight columns and nine rows past the first 2x2 green
    // square
    const Expr xt = sensor.filters == 9;
    const Expr sx = select (xt, 8 + (sgx + 1 - left) % 3, 5);
    const Expr sy = select (xt, 9 + (sgy + 1 - top) % 3, 4);
    const Expr dx = select (xt, 3, 2), dy = select (xt, 3, 1);
    RDom rx (0, (width - 4 - sx + dx - 1) / dx),
        ry (0, (height - 4 - sy + dy - 1) / dy);
    const Expr v = top + sy + dy * ry;
    const Expr u
        = left + sx + dx * x
          + select (xt, 0, dt::bayer_color (left, v, sensor.filters) & 1);
    const Expr ratio
        = select (xt, _xtrans_ratio (raw, u, v), _bayer_ratio (raw, u, v));
    column (x) = maximum (select (u < left + width - 4, ratio, 1.f));
    const Expr peak = maximum (column (rx));
    const Expr correction = select (xt, .2f, 0.f);
    radius () = select (
        peak > 1.f, min (1.5f, correction + sqrt (1.f / log (peak))), 1.5f);

    column.compute_root ();
    if (get_target ().has_gpu_feature ())
      {
        Var xi;
        column.gpu_tile (x, xi, 128, TailStrategy::GuardWithIf);
        radius.gpu_single_thread ();
      }
    else
      column
          .vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (x);
  }
};

// equal radii share a coefficient. Outside the grid the PSF sees black
static Expr
_blur (Func src, Expr x, Expr y, Expr sigma)
{
  std::array<Expr, 21> rings;
  int count[21] = {};
  for (int j = -4; j <= 4; ++j)
    for (int i = -4; i <= 4; ++i)
      if (const int r = i * i + j * j; r <= 20)
        {
          const Expr v = src (x + i, y + j);
          rings[r] = count[r] ? rings[r] + v : v;
          ++count[r];
        }

  // integer squared distances turn a single Gaussian falloff into all 13
  // weights
  const Expr falloff = exp (-.5f / max (1e-14f, sigma * sigma));
  Expr sum = 0.f, norm = 0.f;
  for (int r = 20; r >= 0; --r)
    if (count[r])
      {
        const Expr weight
            = select (r > 5 && sigma < .66f, 0.f, pow (falloff, r));
        sum += weight * rings[r];
        norm += weight * count[r];
      }
  return sum / norm;
}

// fastlog and dt_fast_expf in common/math.h set the shape of the contrast
// response
static Expr
_contrast (Expr value, Expr offset)
{
  const Expr bits = reinterpret<int> (1.f + sqrt (value));
  const Expr mantissa = reinterpret<float> ((bits & 0x007fffff) | 0x3f000000);
  const Expr log2
      = strict_float (bits * 0x1p-23f - 124.22551499f - 1.498030302f * mantissa
                      - 1.72587999f / (.3520887068f + mantissa));
  const Expr t = offset - 200.f * (.6931471805599453f * log2);
  constexpr int one = 0x3f800000, e = 0x402df854;
  const Expr weight
      = 1.f
        / (1.f
           + reinterpret<float> (max (0, cast<int> (one + t * (e - one)))));
  return clamp (1.01011f * (weight - .01f), 0.f, 1.f);
}

template <typename Radius>
class CapturePrepare : public Generator<CapturePrepare<Radius>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" }, cfa{ "cfa" };
  dt::Sensor sensor;
  GeneratorInput<float[3]> white{ "white" };
  GeneratorInput<float> offset{ "offset" }, cutoff{ "cutoff" };
  GeneratorInput<int> cx{ "cx" }, cy{ "cy" };
  GeneratorInput<Radius> radius{ "radius" };
  GeneratorInput<float> boost{ "boost" }, center{ "center" };
  GeneratorOutput<Buffer<float, 3>> luminance{ "luminance" }, mask{ "mask" },
      index{ "index" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr left = input.dim (0).min (), top = input.dim (1).min ();
    const Expr right = input.dim (0).max (), bottom = input.dim (1).max ();
    const Expr edge = min (x - left, y - top, right - x, bottom - y);
    const Region bounds = { { left, input.dim (0).extent () },
                            { top, input.dim (1).extent () } };

    Func samples, contrast;
    const Expr Y
        = clamp (.212671f * input (x, y, 0) + .715160f * input (x, y, 1)
                     + .072169f * input (x, y, 2),
                 0.f, 1.f);
    const Expr limit
        = mux (sensor.color (x, y), { white[0], white[1], white[2], 0.f });
    samples (x, y)
        = Tuple (Y, cast<int> (cfa (x, y, 0) <= limit && Y >= minimum_y));
    luminance (x, y, c) = samples (x, y)[0];

    // dilation and variance use the same 21 samples, but only variance extends
    // to the edge
    const Func src = BoundaryConditions::repeat_edge (samples, bounds);
    const Expr mx = min (2, (right - left) / 2),
               my = min (2, (bottom - top) / 2);
    const Expr u = clamp (x, left + mx, right - mx),
               v = clamp (y, top + my, bottom - my);
    const Expr reference = src (u, v)[0];
    Expr sum = 0.f, sum_sq = 0.f, valid = samples (x, y)[1];
    for (int j = -2; j <= 2; ++j)
      for (int i = -2; i <= 2; ++i)
        if (i * i + j * j <= 5)
          {
            const auto pixel = src (u + i, v + j);
            const Expr delta = pixel[0] - reference;
            sum += delta;
            sum_sq += delta * delta;
            valid = max (valid, pixel[1]);
          }
    const Expr mean_delta = sum / 21.f;
    const Expr mean = max (0x1p-16f, reference + mean_delta);
    const Expr ratio
        = max (0.f, sum_sq / 21.f - mean_delta * mean_delta) / mean;
    const Expr eligible = select (edge >= 2, valid, samples (x, y)[1]);
    contrast (x, y) = select (eligible != 0 && ratio >= cutoff,
                              _contrast (ratio, offset), 0.f);

    const Func padded
        = BoundaryConditions::constant_exterior (contrast, 0.f, bounds);
    const Expr blurred = clamp (_blur (padded, x, y, 2.f), 0.f, 1.f);
    const Expr local = contrast (x, y);
    const Expr sharp = 1.f / (1.f + exp (5.f - 10.f * (local - blurred)));
    mask (x, y, c) = clamp (lerp (blurred, local, sharp), 0.f, 1.f);

    const Expr dx = cast<float> (x - cx), dy = cast<float> (y - cy);
    const Expr distance = sqrt (dx * dx + dy * dy) / max (1, min (cx, cy));
    const Expr corner = max (0.f, distance - .5f - center);
    Expr base;
    if constexpr (std::is_same_v<Radius, float>)
      base = radius;
    else
      base = radius ();
    const Expr sigma
        = (base + boost * corner * corner) * (.125f * min (8, edge));
    index (x, y, c) = clamp (floor (sigma / .01f), 0.f, 255.f);

    dt::interleaved_rgba (input);
    _sensor_layout (cfa, sensor.filters);
    _schedule (this->get_target (), samples.compute_root (), x, y);
    _schedule (this->get_target (), contrast.compute_root (), x, y);
    for (auto *plane : { &luminance, &mask, &index })
      {
        plane->dim (2).set_bounds (0, 1).set_stride (1);
        _schedule (this->get_target (), plane->bound (c, 0, 1), x, y);
      }
  }
};

class CaptureStep : public Generator<CaptureStep>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, base{ "base" }, mask{ "mask" },
      index{ "index" };
  Input<int> divide{ "divide" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    Func plane;
    const Func src = BoundaryConditions::constant_exterior (input, 0.f);
    plane (x, y) = src (x, y, 0);
    const Expr sigma = .01f * index (x, y, 0);
    const Expr blur = _blur (plane, x, y, sigma);
    const Expr value = base (x, y, 0), active = mask (x, y, 0) > 0.f;
    output (x, y, c) = select (
        divide != 0, select (active, value / max (blur, minimum_y), 0.f),
        select (active, value * blur, value));
    output.dim (2).set_bounds (0, 1).set_stride (1);
    _schedule (get_target (), output.bound (c, 0, 1), x, y);
  }
};

class CaptureResult : public Generator<CaptureResult>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, luminance{ "luminance" },
      estimate{ "estimate" }, mask{ "mask" };
  Input<float> display{ "display" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr old = luminance (x, y, 0), amount = mask (x, y, 0);
    const Expr value = lerp (old, estimate (x, y, 0), amount);
    const Expr factor
        = select (amount > 0.f, value / max (old, minimum_y), 1.f);
    const Expr original = input (x, y, c);
    output (x, y, c)
        = select (c == 3, select (display > 0.f, amount * display, original),
                  display > 0.f, original, original * factor);
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

using CaptureAuto = CapturePrepare<Buffer<float, 0>>;
}

HALIDE_REGISTER_GENERATOR (CaptureRadius, dt_capture_radius)
HALIDE_REGISTER_GENERATOR (CapturePrepare<float>, dt_capture_prepare)
HALIDE_REGISTER_GENERATOR (CaptureAuto, dt_capture_prepare_auto)
HALIDE_REGISTER_GENERATOR (CaptureStep, dt_capture_step)
HALIDE_REGISTER_GENERATOR (CaptureResult, dt_capture_result)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
