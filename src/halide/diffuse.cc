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

template<typename Image>
static Expr _highlight(const Image &original, Expr x, Expr y, Expr threshold)
{
  return original(x, y, 0) > threshold || original(x, y, 1) > threshold || original(x, y, 2) > threshold;
}

class DiffuseInpaint : public Generator<DiffuseInpaint>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> origin_x{ "origin_x" }, origin_y{ "origin_y" }, width{ "width" };
  Input<float> threshold{ "threshold" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    // the seed uses the full frame's float index k, including all four
    // channels. Divide k by width before truncating to a 32-bit word
    const Expr row = 4 * cast<uint32_t>(y - origin_y);
    const Expr column = 4 * cast<uint32_t>(x - origin_x);
    const Expr stride = cast<uint32_t>(width);
    const Expr i = row + column / stride;
    const Expr j = row * stride + column - i;
    auto state = dt::noise_state(i, j);
    const Expr flip = ((i | j) & 1) != 0;
    std::vector<Expr> noise;
    for(int channel = 0; channel < 4; ++channel)
    {
      const Expr value = input(x, y, channel);
      noise.push_back(abs(dt::gaussian_noise(value, value, flip, state)));
    }
    output(x, y, c) = select(_highlight(input, x, y, threshold), mux(c, noise), input(x, y, c));
    dt::schedule_rgba(get_target(), input, output, x, y, c);
  }
};

class DiffuseDecompose : public Generator<DiffuseDecompose>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int> step{ "step" };
  Output<Buffer<float, 3>> low{ "low" }, high{ "high" };

  void generate()
  {
    Var x, y, c;
    const Func blur = dt::bspline(input, step);
    low(x, y, c) = blur(x, y, c);
    high(x, y, c) = input(x, y, c) - low(x, y, c);
    dt::schedule_rgba(get_target(), input, low, x, y, c);
    dt::schedule_rgba(get_target(), input, high, x, y, c);
  }
};

using Stencil = std::array<Expr, 9>;

static Stencil _stencil(const Func &src, Expr x, Expr y, Expr c, Expr step)
{
  Stencil pixels;
  for(int k = 0; k < 9; ++k)
    pixels[k] = src(x + (k % 3 - 1) * step, y + (k / 3 - 1) * step, c);
  return pixels;
}

// anisotropic heat transfer, https://www.researchgate.net/publication/220663968
// the vertical derivative sets the cosine. Reversing the sign of the
// diagonal terms would rotate the diffusion across the wrong edge
static Expr _laplacian(const Stencil &pixels, const Stencil &guide, Expr anisotropy)
{
  const Expr vertical = .5f * (guide[7] - guide[1]);
  const Expr horizontal = .5f * (guide[5] - guide[3]);
  const Expr magnitude = sqrt(vertical * vertical + horizontal * horizontal);
  const Expr cs = select(magnitude != 0.f, vertical / magnitude, 1.f);
  const Expr sn = select(magnitude != 0.f, horizontal / magnitude, 0.f);
  const Expr damping = exp(-magnitude * (anisotropy * anisotropy));
  const Expr along = cs * cs + damping * (sn * sn);
  const Expr across = damping * (cs * cs) + sn * sn;
  const Expr a11 = select(anisotropy > 0.f, along, across);
  const Expr a22 = select(anisotropy > 0.f, across, along);
  const Expr cross = .5f * (damping - 1.f) * (cs * sn);
  const Expr diag = select(anisotropy > 0.f, cross, -cross);

  // zero anisotropy selects the isotropic nine-point Laplacian
  const Expr iso = anisotropy == 0.f;
  const Expr d1 = select(iso, .25f, diag), d2 = select(iso, .25f, -diag);
  const Expr h = select(iso, .5f, a11), v = select(iso, .5f, a22);
  const Expr center = select(iso, -3.f, -2.f * (a11 + a22));
  const Stencil kernel = { d1, v, d2, h, center, h, d2, v, d1 };
  Expr result = 0.f;
  for(int k = 0; k < 9; ++k) result += kernel[k] * pixels[k];
  return result;
}

class DiffusePde : public Generator<DiffusePde>
{
public:
  Input<Buffer<float, 3>> original{ "original" }, low{ "low" }, high{ "high" };
  Input<int> step{ "step" };
  Input<float> threshold{ "threshold" }, regularization{ "regularization" }, variance{ "variance" };
  Input<float[4]> anisotropy{ "anisotropy" }, speed{ "speed" };
  Input<float> strength{ "strength" };
  Output<Buffer<float, 3>> output{ "output" };

  void generate()
  {
    Var x, y, c;
    const Stencil l = _stencil(BoundaryConditions::repeat_edge(low), x, y, c, step);
    const Stencil h = _stencil(BoundaryConditions::repeat_edge(high), x, y, c, step);
    Expr energy = 0.f;
    for(const Expr &value : h) energy += value * value;
    const Expr update = speed[0] * _laplacian(l, l, anisotropy[0])
                      + speed[1] * _laplacian(l, h, anisotropy[1])
                      + speed[2] * _laplacian(h, l, anisotropy[2])
                      + speed[3] * _laplacian(h, h, anisotropy[3]);
    const Expr detail = h[4] * strength + update / (variance + regularization * energy);
    const Expr active = threshold <= 0.f || _highlight(original, x, y, threshold);
    // fmaxf maps a zero span exactly at the central radius to zero
    const Expr clipped = select(is_nan(strength), 0.f, max(detail + l[4], 0.f));
    output(x, y, c) = select(active, clipped, h[4] + l[4]);
    dt::interleaved_rgba(low);
    dt::interleaved_rgba(high);
    dt::schedule_rgba(get_target(), original, output, x, y, c);
  }
};
}

HALIDE_REGISTER_GENERATOR(DiffuseInpaint, dt_diffuse_inpaint)
HALIDE_REGISTER_GENERATOR(DiffuseDecompose, dt_diffuse_decompose)
HALIDE_REGISTER_GENERATOR(DiffusePde, dt_diffuse_pde)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
