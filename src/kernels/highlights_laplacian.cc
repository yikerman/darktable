/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "box.h"
#include "cfa.h"
#include "noise.h"
#include "pointwise.h"
#include "rgb_norms.h"

namespace
{
using namespace Halide;

template <typename Image>
void
_mosaic (Image &image)
{
  image.dim (0).set_stride (1);
  image.dim (2).set_bounds (0, 1).set_stride (1);
}

class Interpolate : public Generator<Interpolate>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<uint32_t> filters{ "filters" };
  Input<float[3]> clips{ "clips" }, wb{ "wb" };
  Output<Buffer<float, 3>> rgb{ "rgb" }, mask{ "mask" };

  void
  generate ()
  {
    Var x, y, c;
    _mosaic (input);
    const Func src = BoundaryConditions::repeat_edge (input);
    const Expr color = dt::bayer_color (x, y, filters);
    const Expr column = dt::bayer_color (x, y - 1, filters);
    const Expr row = dt::bayer_color (x - 1, y, filters);
    const Expr edge = x == input.dim (0).min () || x == input.dim (0).max ()
                      || y == input.dim (1).min ()
                      || y == input.dim (1).max ();
    const Expr center = src (x, y, 0);
    const Expr n = src (x, y - 1, 0), s = src (x, y + 1, 0);
    const Expr w = src (x - 1, y, 0), e = src (x + 1, y, 0);
    const Expr nw = src (x - 1, y - 1, 0), ne = src (x + 1, y - 1, 0);
    const Expr sw = src (x - 1, y + 1, 0), se = src (x + 1, y + 1, 0);
    const Expr limit = mux (color, { clips[0], clips[1], clips[2] });
    dt::RGB raw, clipped;
    for (int i = 0; i < 3; ++i)
      {
        raw[i] = select (edge || color == i, center, i == 1,
                         .25f * (n + s + e + w), column == i, .5f * (n + s),
                         row == i, .5f * (w + e), .25f * (nw + ne + se + sw));
        const Expr peak = select (color == i, center, i == 1, max (n, s, e, w),
                                  column == i, max (n, s), row == i,
                                  max (w, e), max (nw, ne, se, sw));
        clipped[i] = select (edge, center > limit, peak > clips[i]);
      }
    const Expr norm = dt::rgb_norm (raw, 5, 0.f);
    rgb (x, y, c) = max (0.f, mux (c, { raw[0] / wb[0], raw[1] / wb[1],
                                        raw[2] / wb[2], norm }));
    Func coverage;
    coverage (x, y, c)
        = cast<float> (mux (c, { clipped[0], clipped[1], clipped[2],
                                 clipped[0] || clipped[1] || clipped[2] }));
    const Func mean = dt::box_mean (get_target (), input, coverage, 2, 4, 1);
    mask (x, y, c) = mean (x, y, c);
    dt::schedule_rgba (get_target (), rgb, mask, x, y, c);
    rgb.bound (c, 0, 4).reorder (c, x, y).unroll (c);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        rgb.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      rgb.vectorize (x, get_target ().natural_vector_size<float> (),
                     TailStrategy::GuardWithIf)
          .parallel (y);
  }
};

class Bilinear : public Generator<Bilinear>
{
public:
  Input<Buffer<float, 3>> input{ "input" };
  Input<int[2]> from{ "from" }, size_in{ "size_in" }, to{ "to" },
      size_out{ "size_out" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    // the sampling grid belongs to the full image, including any partial
    // four-pixel block
    const Expr u = cast<float> (x - to[0]) / size_out[0] * size_in[0];
    const Expr v = cast<float> (y - to[1]) / size_out[1] * size_in[1];
    const Expr i = cast<int> (floor (u)), j = cast<int> (floor (v));
    const Expr dx = min (i + 1, size_in[0] - 1) - u,
               dy = min (j + 1, size_in[1] - 1) - v;
    const Expr a = i + from[0], b = j + from[1];
    const Func src = BoundaryConditions::repeat_edge (input);
    const Expr north = src (a, b, c) * dx + src (a + 1, b, c) * (1.f - dx);
    const Expr south
        = src (a, b + 1, c) * dx + src (a + 1, b + 1, c) * (1.f - dx);
    output (x, y, c) = (1.f - dy) * south + dy * north;
    dt::schedule_rgba (get_target (), input, output, x, y, c);
  }
};

using Pixel = std::array<Expr, 4>;
using Patch = std::array<std::array<Expr, 9>, 4>;

struct Guide
{
  GeneratorInput<float> weight{ "weight" }, noise{ "noise" };
  GeneratorInput<int> salt{ "salt" };

  Pixel
  details (const Patch &hf, const Pixel &mask) const
  {
    Pixel mean, variance;
    for (int c = 0; c < 4; ++c)
      {
        mean[c] = 0.f;
        for (Expr value : hf[c])
          mean[c] += value / 9.f;
        variance[c] = 0.f;
        for (Expr value : hf[c])
          {
            const Expr d = value - mean[c];
            variance[c] += d * d / 9.f;
          }
      }
    // the most detailed color channel guides the other channels
    Expr guide = 3, peak = 0.f;
    for (int c = 0; c < 3; ++c)
      {
        guide = select (variance[c] > peak, c, guide);
        peak = max (variance[c], peak);
      }
    const auto pick = [&] (const Pixel &values)
      { return mux (guide, { values[0], values[1], values[2], values[3] }); };
    const Expr average = pick (mean), var = pick (variance);
    std::array<Expr, 9> delta;
    for (int i = 0; i < 9; ++i)
      delta[i] = pick ({ hf[0][i], hf[1][i], hf[2][i], hf[3][i] }) - average;
    Pixel result;
    for (int c = 0; c < 4; ++c)
      {
        Expr cov = 0.f;
        for (int i = 0; i < 9; ++i)
          cov += (hf[c][i] - mean[c]) * delta[i] / 9.f;
        const Expr slope = select (var > 0.f, max (0.f, cov / var), 0.f);
        const Expr estimate = slope * delta[4] + mean[c];
        const Expr alpha = mask[c] * weight;
        result[c]
            = select (mask[3] > 0.f,
                      alpha * estimate + (1.f - alpha) * hf[c][4], hf[c][4]);
      }
    return result;
  }

  Pixel
  finish (Expr x, Expr y, const Pixel &data, Expr alpha) const
  {
    dt::NoiseState state = dt::noise_state (y, x);
    dt::RGB rgb;
    for (int c = 0; c < 3; ++c)
      {
        const Expr value = data[c], sigma = value * noise;
        const Expr root = 2.f * sqrt (value + .375f);
        const Expr noisy
            = dt::gaussian_noise (root, sigma, c != 1 ? 1 : 0, state);
        const Expr poisson = .25f * (noisy * noisy - sigma * sigma) - .375f;
        rgb[c] = select (salt != 0 && alpha > 0.f,
                         value + alpha * abs (poisson - value), value);
      }
    const Expr norm = max (1e-6f, dt::rgb_norm (rgb, 5, 0.f));
    return { rgb[0] / norm, rgb[1] / norm, rgb[2] / norm, norm };
  }
};

struct Heat
{
  GeneratorInput<float> multiplier{ "multiplier" }, flat{ "flat" };

  Pixel
  details (const Patch &hf, const Pixel &mask) const
  {
    constexpr float kernel[]
        = { .25f, .5f, .25f, .5f, -3.f, .5f, .25f, .5f, .25f };
    Pixel result;
    for (int c = 0; c < 3; ++c)
      {
        Expr laplacian = 0.f;
        for (int i = 0; i < 9; ++i)
          laplacian += hf[c][i] * kernel[i];
        const Expr change
            = mask[c] * multiplier * (laplacian - flat * hf[c][4]);
        result[c] = hf[c][4] + select (mask[3] > 0.f, change, 0.f);
      }
    result[3] = hf[3][4];
    return result;
  }

  Pixel
  finish (Expr, Expr, const Pixel &data, Expr alpha) const
  {
    const Expr norm = dt::rgb_norm ({ data[0], data[1], data[2] }, 5, 0.f);
    const Expr divisor = select (alpha > 0.f && norm > 1e-4f, norm, 1.f);
    return { data[0] / divisor * data[3], data[1] / divisor * data[3],
             data[2] / divisor * data[3], data[3] };
  }
};

template <typename Operation>
class Rebuild : public Generator<Rebuild<Operation>>
{
public:
  GeneratorInput<Buffer<float, 3>> high{ "high" }, low{ "low" },
      mask{ "mask" }, sum{ "sum" };
  GeneratorInput<int> step{ "step" }, last{ "last" };
  Operation op;
  GeneratorOutput<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Func src = BoundaryConditions::repeat_edge (high);
    Patch hf;
    Pixel alpha;
    for (int k = 0; k < 4; ++k)
      {
        alpha[k] = mask (x, y, k);
        for (int i = 0; i < 9; ++i)
          hf[k][i] = src (x + (i % 3 - 1) * step, y + (i / 3 - 1) * step, k);
      }
    Pixel result = op.details (hf, alpha), residual;
    for (int k = 0; k < 4; ++k)
      {
        result[k] += select (step == 1, 0.f, sum (x, y, k));
        residual[k] = max (0.f, result[k] + low (x, y, k));
      }
    const Pixel final = op.finish (x, y, residual, alpha[3]);
    output (x, y, c) = select (
        last != 0, mux (c, { final[0], final[1], final[2], final[3] }),
        mux (c, { result[0], result[1], result[2], result[3] }));
    dt::interleaved_rgba (low);
    dt::interleaved_rgba (mask);
    dt::interleaved_rgba (sum);
    dt::schedule_rgba (this->get_target (), high, output, x, y, c);
  }
};

class Remosaic : public Generator<Remosaic>
{
public:
  Input<Buffer<float, 3>> input{ "input" }, rgb{ "rgb" }, mask{ "mask" };
  Input<uint32_t> filters{ "filters" };
  Input<float[3]> wb{ "wb" };
  Output<Buffer<float, 3>> output{ "output" };

  void
  generate ()
  {
    Var x, y, c;
    const Expr color = dt::bayer_color (x, y, filters);
    const Expr alpha = clamp (mask (x, y, 3), 0.f, 1.f);
    const Expr value
        = max (0.f, rgb (x, y, color) * mux (color, { wb[0], wb[1], wb[2] }));
    output (x, y, c) = lerp (input (x, y, 0), value, alpha);
    _mosaic (input);
    _mosaic (output);
    dt::interleaved_rgba (rgb);
    dt::interleaved_rgba (mask);
    output.bound (c, 0, 1);
    if (get_target ().has_gpu_feature ())
      {
        Var xi, yi;
        output.gpu_tile (x, y, xi, yi, 16, 16, TailStrategy::GuardWithIf);
      }
    else
      output
          .vectorize (x, get_target ().natural_vector_size<float> (),
                      TailStrategy::GuardWithIf)
          .parallel (y);
  }
};
}

HALIDE_REGISTER_GENERATOR (Interpolate, dt_highlights_interpolate)
HALIDE_REGISTER_GENERATOR (Bilinear, dt_highlights_bilinear)
HALIDE_REGISTER_GENERATOR (Rebuild<Guide>, dt_highlights_guide)
HALIDE_REGISTER_GENERATOR (Rebuild<Heat>, dt_highlights_heat)
HALIDE_REGISTER_GENERATOR (Remosaic, dt_highlights_remosaic)
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
