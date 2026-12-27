/*
    This file is part of darktable,
    Copyright (C) 2016-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "pointwise.h"

#include <type_traits>
#include <variant>

namespace
{
using namespace Halide;

constexpr int samples = 6;

// channel zero guides interpolation between six curves sampled at bin centers
struct Remap
{
  GeneratorInput<float> sigma{ "sigma" }, shadows{ "shadows" },
      highlights{ "highlights" }, clarity{ "clarity" };

  Expr
  operator() (Expr light, Expr k) const
  {
    const Expr center = (k - .5f) / samples;
    const Expr delta = light - center;
    const Expr slope = select (delta > 0.f, shadows, highlights);
    const Expr distance = abs (delta);
    const Expr t = min (1.f, distance / (2.f * sigma));
    const Expr contrast
        = select (distance > 2.f * sigma, sigma + slope * (distance - sigma),
                  sigma * t * (2.f + (slope - 1.f) * t));

    // dt_fast_expf in common/math.h defines the midtone response
    constexpr int one = 0x3f800000, e = 0x402df854;
    const Expr power = -delta * delta / (2.f * sigma * sigma / 3.f);
    const Expr response
        = reinterpret<float> (cast<int> (max (0.f, one + power * (e - one))));
    return center + select (delta > 0.f, contrast, -contrast)
           + clarity * delta * response;
  }
};

struct Reduced
{
  GeneratorInput<int> left{ "left" }, top{ "top" }, right{ "right" },
      bottom{ "bottom" };
};

template <typename Image>
void
pyramid_layout (Image &image)
{
  image.dim (0).set_stride (1);
  image.dim (2).set_bounds (0, samples + 1);
}

template <typename Stage>
void
schedule_plane (const Target &target, Stage &stage, Var x, Var y)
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

template <typename Curve> class Reduce : public Generator<Reduce<Curve>>
{
public:
  GeneratorInput<Buffer<float, 3>> input{ "input" };
  std::conditional_t<std::is_same_v<Curve, Remap>, Remap, std::monostate>
      curve;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, k;
    Func fine, vertical;
    const Func edge = BoundaryConditions::repeat_edge (input);
    if constexpr (std::is_same_v<Curve, Remap>)
      {
        dt::interleaved_rgba (input);
        const Expr light
            = edge (x + input.dim (0).min (), y + input.dim (1).min (), 0)
              * .01f;
        fine (x, y, k) = select (k == 0, light, curve (light, k));
      }
    else
      {
        pyramid_layout (input);
        fine (x, y, k) = edge (x, y, k);
      }
    const Expr u = 2 * x, v = 2 * y;
    vertical (x, y, k) = (fine (x, v - 2, k) + fine (x, v + 2, k)
                          + 4.f * (fine (x, v - 1, k) + fine (x, v + 1, k))
                          + 6.f * fine (x, v, k))
                         / 16.f;
    output (x, y, k)
        = (vertical (u - 2, y, k) + vertical (u + 2, y, k)
           + 4.f * (vertical (u - 1, y, k) + vertical (u + 1, y, k))
           + 6.f * vertical (u, y, k))
          / 16.f;
    pyramid_layout (output);
    output.bound (k, 0, samples + 1).reorder (k, x, y).unroll (k);
    if (this->get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        constexpr int w = 32, h = 4;
        output.gpu_tile (x, y, xi, yi, w, h, TailStrategy::GuardWithIf);
        // w coarse samples span 2 * (w - 1) fine intervals plus the five taps
        vertical.compute_at (output, x)
            .bound (k, 0, samples + 1)
            .reorder (k, x, y)
            .unroll (k)
            .bound_extent (x, 2 * w + 3)
            .bound_extent (y, h)
            .tile (x, y, xi, yi, w, h, TailStrategy::GuardWithIf)
            .gpu_threads (xi, yi);
      }
    else
      schedule_plane (this->get_target (), output, x, y);
  }
};

// even samples use 1:6:1, odd samples lie halfway between two coarse samples
template <typename Read>
Expr
expand (Expr p, Read read)
{
  const Expr a = read ((p - 1) / 2), b = read (p / 2), c = read (p / 2 + 1);
  return select ((p & 1) == 0, (a + 6.f * b + c) / 8.f, (b + c) / 2.f);
}

template <typename Curve>
class Reconstruct : public Generator<Reconstruct<Curve>>
{
  static constexpr bool finest = std::is_same_v<Curve, Remap>;

public:
  GeneratorInput<Buffer<float, 3>> fine{ "fine" }, coarse{ "coarse" },
      base{ "base" };
  Curve curve;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    pyramid_layout (coarse);
    // the coarsest base is the guide itself, subsequent bases are single
    // planes
    base.dim (0).set_stride (1);
    base.dim (2).set_min (0);
    Expr u, v;
    if constexpr (finest)
      {
        u = x - fine.dim (0).min ();
        v = y - fine.dim (1).min ();
      }
    else
      {
        u = clamp (x, curve.left, curve.right);
        v = clamp (y, curve.top, curve.bottom);
      }
    const Func detail = BoundaryConditions::repeat_edge (fine);
    const Func levels = BoundaryConditions::repeat_edge (coarse);
    const Func previous = BoundaryConditions::repeat_edge (base);
    const auto upsample = [&] (const Func &image, Expr channel)
      {
        return expand (v,
                       [&] (Expr j)
                         {
                           return expand (u, [&] (Expr i)
                                            { return image (i, j, channel); });
                         });
      };

    const Expr light = detail (x, y, 0) * (finest ? .01f : 1.f);
    const Expr bin = clamp (light * samples + .5f, 1.f, float (samples));
    const Expr lo = min (cast<int> (bin), samples - 1);
    const auto laplacian = [&] (Expr k)
      {
        Expr value;
        if constexpr (finest)
          value = curve (light, k);
        else
          value = detail (x, y, k);
        return value - upsample (levels, k);
      };
    const Expr result = upsample (previous, 0)
                        + lerp (laplacian (lo), laplacian (lo + 1), bin - lo);
    if constexpr (finest)
      {
        output (x, y, c) = select (c == 0, result * 100.f, fine (x, y, c));
        dt::schedule_rgba (this->get_target (), fine, output, x, y, c);
      }
    else
      {
        pyramid_layout (fine);
        output (x, y, c) = result;
        output.dim (2).set_bounds (0, 1);
        schedule_plane (this->get_target (), output, x, y);
      }
  }
};

using First = Reduce<Remap>;
using Down = Reduce<Reduced>;
using Up = Reconstruct<Reduced>;
using Last = Reconstruct<Remap>;
}

HALIDE_REGISTER_GENERATOR (First, dt_bilat_start)
HALIDE_REGISTER_GENERATOR (Down, dt_bilat_reduce)
HALIDE_REGISTER_GENERATOR (Up, dt_bilat_expand)
HALIDE_REGISTER_GENERATOR (Last, dt_bilat_finish)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
