/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/denoiseprofile/process.h"
#include "kernels/denoiseprofile_inverse.h"
#include "kernels/denoiseprofile_shrink.h"
#include "kernels/denoiseprofile_threshold.h"
#include "kernels/denoiseprofile_variance.h"
#include "kernels/denoiseprofile_vst.h"
#include "kernels/denoiseprofile_wavelet.h"
#include "kernels/nlmeans_profiled.h"
#include "ops/denoiseprofile/search.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace dt::ops
{
namespace
{
using s = denoiseprofile_settings;
using rgb = std::array<float, 3>;
using matrix = std::array<float, 9>;
constexpr matrix identity{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };

struct stabilization
{
  rgb white, power, gain, bias;
  float offset;
  matrix forward = identity, inverse = identity;

  stabilization (const s &p, sensor_levels wb, float scale)
  {
    if (!p.wb_adaptive_anscombe)
      wb.fill ((wb[0] + wb[1] + wb[2]) / 3);
    const bool yuv
        = p.wavelets () && p.wavelet_color_mode == denoise_color::yuv;
    const float strength = p.strength * scale * (yuv ? 2.5f : 1.f);
    const float a = p.profile->a[1] * (.05f / std::pow (.05f, p.shadows));
    offset = p.profile->b[1];
    for (int c = 0; c < 3; ++c)
      {
        white[c] = yuv ? 1.f : wb[c] * strength;
        // the inverse has a pole at 2. outside its domain use the slider limit
        const float exponent
            = std::max (0.f, p.shadows + .1f * std::log (scale / wb[c]));
        power[c] = 1.f - .5f * (exponent < 2.f ? exponent : 1.8f);
        gain[c] = 1.f / (std::sqrt (a) * power[c]);
        bias[c] = (p.bias - .5f * std::log (scale))
                  * (yuv ? wb[c] * strength : 1.f);
      }
    if (yuv)
      {
        const float r = 1 / wb[0], g = 1 / wb[1], b = 1 / wb[2],
                    sum = r + g + b;
        const float y = sum * std::numbers::sqrt3_v<float> / strength;
        const float u = std::hypot (wb[0], wb[2]) * strength;
        const float v = std::hypot (wb[0], 2 * wb[1], wb[2]) * strength;
        forward
            = { r * y, 1 / u, 1 / v, g * y, 0, -2 / v, b * y, -1 / u, 1 / v };
        // R and B straddle their mean by U*u/2, G differs from it by -V*v/2
        const float level = 1 / (sum * y), du = (b - r) * u / (2 * sum),
                    dv = g * v / (2 * sum);
        inverse = { level,      level, level,      du + u / 2, du,
                    du - u / 2, dv,    dv - v / 2, dv };
      }
  }

  image_buffer
  apply (device_chain &chain, const image_buffer &input) const
  {
    auto output
        = chain.allocate (input.bounds (), input.format (), input.grid ());
    const auto &[a, b, c, d, e, f, g, h, i] = forward;
    chain.submit (kernels::denoiseprofile_vst, input, white[0], white[1],
                  white[2], power[0], power[1], power[2], gain[0], gain[1],
                  gain[2], offset, a, b, c, d, e, f, g, h, i, output);
    return output;
  }

  image_buffer
  restore (device_chain &chain, const image_buffer &input) const
  {
    auto output
        = chain.allocate (input.bounds (), input.format (), input.grid ());
    const auto &[a, b, c, d, e, f, g, h, i] = inverse;
    chain.submit (kernels::denoiseprofile_inverse, input, white[0], white[1],
                  white[2], power[0], power[1], power[2], gain[0], gain[1],
                  gain[2], offset, a, b, c, d, e, f, g, h, i, bias[0], bias[1],
                  bias[2], output);
    return output;
  }
};

int
_scales (const operation_frame &frame, float scale)
{
  const auto bounds = frame.bounds;
  const float dimension = std::max (bounds.width, bounds.height) / frame.scale;
  const float support = std::min (257.f, .2f * dimension);
  if (support <= 3)
    return 0;
  int count = 0;
  // half an octave beyond the largest support (iop/denoiseprofile.c:1445)
  while (count < 7
         && (2 * (2 << count) + 1) / scale - 1
                <= (support - 1) * std::numbers::sqrt2_v<float>)
    ++count;
  return std::min (bounds.width, bounds.height) < (1 << count) ? 0 : count;
}

struct wavelet_band
{
  image_buffer coarse;
  std::shared_ptr<Halide::Runtime::Buffer<float>> limits;
};

wavelet_band
_band (device_chain &chain, const image_buffer &fine, const s &p, int level,
       int levels)
{
  const float variance = std::pow (70.f / 256.f, float (level));
  auto coarse = invoke_image (chain, fine.bounds (), fine.format (),
                              fine.grid (), kernels::denoiseprofile_wavelet,
                              fine, 1 << level, variance);
  if (p.thresholds)
    {
      auto limits = std::make_shared<Halide::Runtime::Buffer<float>> (3);
      std::ranges::copy ((*p.thresholds)[level], limits->data ());
      return { std::move (coarse), std::move (limits) };
    }
  const auto force = [&] (int channel)
    {
      const float f
          = std::clamp (p.bands[channel][levels - 1 - level], 0.f, 1.f);
      return 4 * f * f;
    };
  const bool separate = p.wavelet_color_mode == denoise_color::rgb;
  const float all = separate ? 8 * force (0) : 8;
  auto limits = chain.array<float> ({ 3 });
  chain.submit (kernels::denoiseprofile_threshold, fine, coarse, variance,
                all * force (separate ? 1 : 4), all * force (separate ? 2 : 5),
                all * force (separate ? 3 : 5), limits);
  return { std::move (coarse), std::move (limits) };
}

image_buffer
_wavelets (device_chain &chain, image_buffer fine, const s &p, int levels)
{
  auto result = fine;
  for (int level = 0; level < levels; ++level)
    {
      auto [coarse, limits] = _band (chain, fine, p, level, levels);
      result = invoke_image (chain, fine.bounds (), fine.format (),
                             fine.grid (), kernels::denoiseprofile_shrink,
                             fine, coarse, result, limits);
      fine = std::move (coarse);
    }
  return result;
}

image_buffer
_patches (device_chain &chain, const image_buffer &signal, const s &p,
          bool preview)
{
  const denoise_search search (p, signal.grid ().scale, preview);
  const int r = search.radius, n = (2 * r + 1) * (2 * r + 1);
  auto offsets = std::make_shared<Halide::Runtime::Buffer<int>> (2 * n);
  int index = 0;
  for (int y = -r; y <= r; ++y)
    for (int x = -r; x <= r; ++x)
      {
        (*offsets) (index++) = search.offset (x, y);
        (*offsets) (index++) = search.offset (y, x);
      }
  const int side = 2 * search.patch + 1;
  auto output
      = chain.allocate (signal.bounds (), signal.format (), signal.grid ());
  chain.submit (kernels::nlmeans_profiled, signal, offsets, search.patch,
                .045f / (side * side), p.central_pixel_weight * search.scale,
                output);
  return output;
}
}

denoiseprofile_settings
denoiseprofile_resolve (device_chain &chain, const image_buffer &input,
                        const s &settings, const operation_context &context)
{
  auto p = resolve_denoise (settings, *context.frame.facts);
  const float scale = float (std::min (1., context.frame.scale));
  const int levels = _scales (context.frame, scale);
  std::vector<rgb> thresholds (levels);
  if (levels)
    {
      const stabilization transform (p, context.sensor_gains, scale);
      auto fine = transform.apply (chain, input);
      for (int level = 0; level < levels; ++level)
        {
          auto [coarse, limits] = _band (chain, fine, p, level, levels);
          chain.read_host (limits);
          std::copy_n (limits->data (), 3, thresholds[level].begin ());
          fine = std::move (coarse);
        }
    }
  p.thresholds = std::move (thresholds);
  return p;
}

image_buffer
denoiseprofile (device_chain &chain, const image_buffer &input,
                const s &settings, const operation_context &context)
{
  if (settings.mode == denoise_mode::variance)
    return input;
  const float scale = float (std::min (1., context.frame.scale));
  const int levels = settings.wavelets () ? _scales (context.frame, scale) : 0;
  if (settings.wavelets () && !levels)
    return input;
  const auto p = resolve_denoise (settings, *context.frame.facts);
  const stabilization transform (p, context.sensor_gains, scale);
  auto signal = transform.apply (chain, input);
  const auto denoised
      = levels ? _wavelets (chain, std::move (signal), p, levels)
               : _patches (chain, signal, p,
                           context.purpose != render_purpose::export_file);
  return transform.restore (chain, denoised);
}

std::array<float, 3>
denoiseprofile_variance (device_chain &chain, const image_buffer &input,
                         const s &settings, const operation_context &context)
{
  const stabilization transform (
      resolve_denoise (settings, *context.frame.facts), context.sensor_gains,
      1);
  const auto signal = transform.apply (chain, input);
  const auto variance = chain.array<float> ({ 3 });
  chain.submit (kernels::denoiseprofile_variance, signal, variance);
  chain.read_host (variance);
  return { (*variance) (0), (*variance) (1), (*variance) (2) };
}
}
