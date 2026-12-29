/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/diffuse_decompose.h"
#include "kernels/highlights_analyze.h"
#include "kernels/highlights_analyze_linear.h"
#include "kernels/highlights_bilinear.h"
#include "kernels/highlights_clip.h"
#include "kernels/highlights_guide.h"
#include "kernels/highlights_heat.h"
#include "kernels/highlights_inpaint.h"
#include "kernels/highlights_interpolate.h"
#include "kernels/highlights_lch.h"
#include "kernels/highlights_lch_xtrans.h"
#include "kernels/highlights_opposed.h"
#include "kernels/highlights_opposed_linear.h"
#include "kernels/highlights_raster.h"
#include "kernels/highlights_remosaic.h"
#include "ops/highlights/segments.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
namespace
{
constexpr sample_format rgba{ color_model::rgb, channel_role::padding };

float
_threshold (float clip, highlight_method method)
{
  switch (method)
    {
    case highlight_method::clip:
    case highlight_method::lch:
      return clip;
    case highlight_method::laplacian:
      return .995f * clip;
    default:
      return .987f * clip;
    }
}

void
_resize (device_chain &chain, const image_buffer &from, const image_buffer &to)
{
  const auto a = from.bounds (), b = to.bounds ();
  chain.submit (kernels::highlights_bilinear, from, a.x, a.y, a.width,
                a.height, b.x, b.y, b.width, b.height, to);
}

image_buffer
_laplacian (device_chain &chain, const image_buffer &input,
            const highlights_settings &p, std::uint32_t filters, float clip,
            const sensor_levels &g)
{
  const auto area = input.bounds ();
  const pixel_rect small{ 0, 0, std::max (1, area.width / 4),
                          std::max (1, area.height / 4) };
  const auto band = [&] { return chain.allocate (small, rgba); };
  auto rgb = chain.allocate (area, rgba),
       coverage = chain.allocate (area, rgba);
  chain.submit<2> (kernels::highlights_interpolate, input, filters,
                   clip * g[0], clip * g[1], clip * g[2], g[0], g[1], g[2],
                   rgb, coverage);
  auto mask = band (), high = band ();
  std::array low{ band (), band () }, sum{ band (), band () };
  _resize (chain, coverage, mask);
  _resize (chain, rgb, sum[0]);

  const auto zoom = std::max (1., 4 / input.grid ().scale);
  const int scales
      = std::clamp (int (std::ceil (p.scales - std::log2 (zoom))), 1, 12);
  // bspline.h:35-39. variances add, and each doubling quadruples variance
  constexpr double sigma = 1.0553651328015339;
  constexpr float multiplier = 1.f / 3.182727439285017f;
  int index = 0;
  for (int iteration = 0; iteration < p.iterations; ++iteration)
    for (int pass = 0; pass < 2; ++pass)
      {
        auto current = sum[index];
        for (int s = 0; s < scales; ++s)
          {
            const int step = 1 << s;
            const bool last = s + 1 == scales;
            auto &blur = low[s % 2], &next = sum[1 - index];
            chain.reuse (blur);
            chain.reuse (high);
            chain.reuse (next);
            chain.submit<2> (kernels::diffuse_decompose, current, step, blur,
                             high);
            if (!pass)
              {
                const float weight
                    = 3. / (sigma * sigma * (std::exp2 (8 * s + 2) - 1));
                chain.submit (kernels::highlights_guide, high, blur, mask,
                              sum[index], step, last, weight,
                              float (p.noise_level / zoom),
                              iteration + 1 == p.iterations, next);
              }
            else
              chain.submit (kernels::highlights_heat, high, blur, mask,
                            sum[index], step, last, multiplier, p.solid_color,
                            next);
            index = 1 - index;
            current = blur;
          }
      }
  chain.reuse (rgb);
  _resize (chain, sum[index], rgb);
  return invoke_image (chain, area, input.format (), input.grid (),
                       kernels::highlights_remosaic, input, rgb, coverage,
                       filters, g[0], g[1], g[2]);
}

mosaic_pattern
_pattern (const input_facts &facts)
{
  return facts.mosaic () ? mosaic_pattern (facts) : mosaic_pattern{};
}
}

static image_buffer
_reconstruct (device_chain &chain, const image_buffer &input,
              const highlights_settings &p, const operation_context &context)
{
  const auto &facts = *context.frame.facts;
  if (facts.kind () == input_kind::monochrome)
    return input;
  const auto method = p.method (facts.kind ());
  const auto sensor = _pattern (facts);
  const auto [a, b, c] = sensor.words;
  const auto &g = context.saturation;
  const float clip = _threshold (p.clip, method);
  const auto mask = context.view ? context.view->as<highlights_view> ().mask
                                 : highlight_mask::off;
  const bool visualize = mask == highlight_mask::clipped;
  const auto area = input.bounds ();
  const auto format = input.format ();
  const auto grid = input.grid ();
  if (visualize || method == highlight_method::clip)
    {
      // only sensor indicators follow channel gains. on a rendered original
      // the threshold applies directly to the current working RGB
      const auto thresholds
          = visualize && facts.raw () ? g : sensor_levels{ 1, 1, 1, 1 };
      return invoke_image (
          chain, area, format, grid, kernels::highlights_clip, input,
          sensor.filters, a, b, c, clip * thresholds[0], clip * thresholds[1],
          clip * thresholds[2], clip * thresholds[1], visualize);
    }
  if (method == highlight_method::lch)
    return invoke_image (chain, area, format, grid,
                         facts.xtrans ? kernels::highlights_lch_xtrans
                                      : kernels::highlights_lch,
                         input, sensor.filters, a, b, c, clip);
  if (method == highlight_method::inpaint)
    return invoke_image (chain, area, format, grid,
                         kernels::highlights_inpaint, input, sensor.filters, a,
                         b, c, clip * g[0], clip * g[1], clip * g[2]);
  if (method == highlight_method::laplacian)
    return _laplacian (chain, input, p, sensor.filters, clip, g);

  // rawprepare has already applied the reference illuminant
  const bool linear = facts.kind () == input_kind::linear_raw;
  const auto analysis
      = invoke_image (chain, { 0, 0, 1, 1 }, rgba, {},
                      linear ? kernels::highlights_analyze_linear
                             : kernels::highlights_analyze,
                      input, sensor.filters, a, b, c, clip * g[0], clip * g[1],
                      clip * g[2], 1.f, 1.f, 1.f);
  if (context.reading && method == highlight_method::opposed)
    {
      chain.read_host (analysis);
      context.reading->emplace (analysis (0, 0, 3) != 0.f);
    }
  auto opposed
      = invoke_image (chain, area, format, grid,
                      linear ? kernels::highlights_opposed_linear
                             : kernels::highlights_opposed,
                      input, sensor.filters, a, b, c, clip * g[0], clip * g[1],
                      clip * g[2], 1.f, 1.f, 1.f, analysis);
  if (method == highlight_method::segments)
    return highlight_segments (chain, input, opposed, sensor, g, p, clip,
                               mask);
  return opposed;
}

image_buffer
highlights (device_chain &chain, const image_buffer &input,
            const highlights_settings &p, const operation_context &context)
{
  auto result = _reconstruct (chain, input, p, context);
  if (context.raster && !context.view
      && context.frame.facts->kind () != input_kind::monochrome)
    *context.raster = highlights_raster (chain, result, p, context);
  return result;
}

image_buffer
highlights_raster (device_chain &chain, const image_buffer &candidate,
                   const highlights_settings &p,
                   const operation_context &context)
{
  const auto &facts = *context.frame.facts;
  const auto sensor = _pattern (facts);
  const auto [a, b, c] = sensor.words;
  // linear RAW reports the post-clip levels to the mask (highlights.c:933-946)
  const auto g = facts.kind () == input_kind::linear_raw
                     ? p.saturation (facts.kind (), context.saturation)
                     : context.saturation;
  const float clip = _threshold (p.clip, p.method (facts.kind ()));
  return invoke_image (
      chain, context.window, { color_model::none, channel_role::coverage },
      candidate.grid (), kernels::highlights_raster, candidate, sensor.filters,
      a, b, c, clip * g[0], clip * g[1], clip * g[2], clip);
}
}
