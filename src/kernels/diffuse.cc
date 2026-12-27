/*
    This file is part of darktable,
    Copyright (C) 2021-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "bspline.h"
#include "noise.h"
#include "pointwise.h"

namespace
{
using namespace Halide;

template <typename Image>
static Expr
_highlight (const Image &original, Expr x, Expr y, Expr threshold)
{
  return original (x, y, 0) > threshold || original (x, y, 1) > threshold
         || original (x, y, 2) > threshold;
}

class DiffuseInpaint : public Generator<DiffuseInpaint>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> origin_x{ "origin_x" }, origin_y{ "origin_y" }, width{ "width" };
  Input<float> threshold{ "threshold" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // the seed uses the full frame's float index k, including all four
    // channels. Divide k by width before truncating to a 32-bit word
    const Expr row = 4 * cast<uint32_t> (y - origin_y);
    const Expr column = 4 * cast<uint32_t> (x - origin_x);
    const Expr stride = cast<uint32_t> (width);
    const Expr i = row + column / stride;
    const Expr j = row * stride + column - i;
    auto state = dt::noise_state (i, j);
    const Expr flip = ((i | j) & 1) != 0;
    std::vector<Expr> noise;
    for (int channel = 0; channel < 4; ++channel)
      {
        const Expr value = input (x, y, channel);
        noise.push_back (abs (dt::gaussian_noise (value, value, flip, state)));
      }
    output (x, y, c) = select (c < 3 && _highlight (input, x, y, threshold),
                               mux (c, noise), input (x, y, c));
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

// the stencils act on independent channels. Keep neighboring lanes on
// consecutive floats, including when both bands are written together
static void
_schedule (const Target &target, Func result, Var x, Var y, Var c, Expr step)
{
  auto buffers = result.output_buffers ();
  buffers.front ().dim (2).set_bounds (0, 4);
  for (auto &buffer : buffers)
    {
      buffer.dim (0).set_stride (4);
      buffer.dim (2).set_stride (1);
    }
  result.bound (c, 0, 4).reorder (c, x, y);
  // rows one stencil step apart share input rows. Visit them consecutively
  // on the CPU and let each OpenCL lane reuse samples across four outputs
  Var position, phase;
  if (target.has_gpu_feature ())
    {
      if (target.has_feature (Target::OpenCL))
        {
          Var row;
          result.split (y, position, phase, step, TailStrategy::GuardWithIf)
              .split (position, position, row, 4, TailStrategy::GuardWithIf)
              .reorder (row, c, x, phase, position)
              .unroll (row)
              .fuse (phase, position, y);
        }
      Var xi, yi;
      result.fuse (c, x, x).gpu_tile (x, y, xi, yi, 128, 1,
                                      TailStrategy::GuardWithIf);
    }
  else
    result.split (y, position, phase, step, TailStrategy::GuardWithIf)
        .reorder (c, x, position, phase)
        .fuse (position, phase, y)
        .vectorize (c)
        .vectorize (x, target.natural_vector_size<float> () / 4,
                    TailStrategy::GuardWithIf)
        .parallel (y);
}

class DiffuseDecompose : public Generator<DiffuseDecompose>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> step{ "step" };
  Output<Func> bands{ "bands", { Float (32), Float (32) }, 3 };

  void
  generate ()
  {
    Var x, y, c;
    const Func blur = dt::bspline (input, step);
    const Expr value = input (x, y, c);
    const Expr low = select (c == 3, value, blur (x, y, c));
    bands (x, y, c) = Tuple (low, select (c == 3, 0.f, value - low));
    dt::interleaved_rgba (input);
    _schedule (get_target (), bands, x, y, c, step);
  }
};

using Stencil = std::array<Expr, 9>;

static Stencil
_stencil (const Func &src, Expr x, Expr y, Expr c, Expr step)
{
  Stencil pixels;
  for (int k = 0; k < 9; ++k)
    pixels[k] = src (x + (k % 3 - 1) * step, y + (k / 3 - 1) * step, c);
  return pixels;
}

// anisotropic heat transfer,
// https://www.researchgate.net/publication/220663968
static Expr
_laplacian (const Stencil &pixels, const Stencil &guide, Expr anisotropy)
{
  const Expr dxx = pixels[3] + pixels[5] - 2.f * pixels[4];
  const Expr dyy = pixels[1] + pixels[7] - 2.f * pixels[4];
  const Expr dxy = .5f * (pixels[0] + pixels[8] - pixels[2] - pixels[6]);
  const Expr isotropic
      = .5f * (dxx + dyy) - pixels[4]
        + .25f * (pixels[0] + pixels[8] + pixels[2] + pixels[6]);

  // damp the second derivative along the gradient or its perpendicular.
  // a flat guide leaves the five-point Laplacian unchanged
  const Expr vertical = .5f * (guide[7] - guide[1]);
  const Expr horizontal = .5f * (guide[5] - guide[3]);
  const Expr magnitude = sqrt (vertical * vertical + horizontal * horizontal);
  const Expr damping = exp (-magnitude * (anisotropy * anisotropy));
  // normalize before contraction so repeated sharpening cannot overflow
  // a product of three light-dependent terms
  const Expr x = select (magnitude == 0.f, 0.f, horizontal / magnitude);
  const Expr y = select (magnitude == 0.f, 0.f, vertical / magnitude);
  const Expr u = select (anisotropy > 0.f, x, y);
  const Expr v = select (anisotropy > 0.f, y, -x);
  const Expr directional = u * u * dxx + v * v * dyy + u * v * dxy;
  return select (anisotropy == 0.f, isotropic,
                 dxx + dyy + (damping - 1.f) * directional);
}

class DiffusePde : public Generator<DiffusePde>
{
public:
  Input<Buffer<float, 3>> original{ "original" }, low{ "low" }, high{ "high" };
  Input<int> step{ "step" };
  Input<float> threshold{ "threshold" }, regularization{ "regularization" },
      variance{ "variance" };
  Input<float[4]> anisotropy{ "anisotropy" }, speed{ "speed" };
  Input<float> strength{ "strength" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Stencil l
        = _stencil (BoundaryConditions::repeat_edge (low), x, y, c, step);
    const Stencil h
        = _stencil (BoundaryConditions::repeat_edge (high), x, y, c, step);
    Expr energy = 0.f;
    for (const Expr &value : h)
      energy += value * value;
    const Expr update = speed[0] * _laplacian (l, l, anisotropy[0])
                        + speed[1] * _laplacian (l, h, anisotropy[1])
                        + speed[2] * _laplacian (h, l, anisotropy[2])
                        + speed[3] * _laplacian (h, h, anisotropy[3]);
    const Expr detail
        = h[4] * strength + update / (variance + regularization * energy);
    const Expr active
        = threshold <= 0.f || _highlight (original, x, y, threshold);
    const Expr restored = detail + l[4];
    // fmaxf in diffuse.c:1146 also maps undefined updates to zero
    const Expr clipped = select (is_nan (restored), 0.f, max (restored, 0.f));
    output (x, y, c) = select (c == 3, l[4], active, clipped, h[4] + l[4]);
    dt::interleaved_rgba (low);
    dt::interleaved_rgba (high);
    dt::interleaved_rgba (original);
    _schedule (get_target (), output, x, y, c, step);

    // share equal diffusion tensors or drop unused stencil terms
    auto unmasked = output.specialize (threshold <= 0.f);
    unmasked.specialize (anisotropy[0] == anisotropy[2]
                         && anisotropy[1] == anisotropy[3]);
    unmasked.specialize (speed[1] == 0.f && speed[2] == 0.f);
    unmasked.specialize (speed[2] == 0.f && speed[3] == 0.f);
  }
};
}

HALIDE_REGISTER_GENERATOR (DiffuseInpaint, dt_diffuse_inpaint)
HALIDE_REGISTER_GENERATOR (DiffuseDecompose, dt_diffuse_decompose)
HALIDE_REGISTER_GENERATOR (DiffusePde, dt_diffuse_pde)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
