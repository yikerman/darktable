/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/filmicrgb.h"
#include "kernels/filmicrgb_clipping.h"
#include "kernels/filmicrgb_inpaint.h"
#include "kernels/filmicrgb_legacy.h"
#include "kernels/filmicrgb_mask.h"
#include "kernels/filmicrgb_ratios.h"
#include "kernels/filmicrgb_wavelet.h"
#include "ops/filmicrgb/settings.h"
#include "runtime/matrix.h"
#include "runtime/operation.h"
#include "runtime/point.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
static image_buffer
_reconstruct (device_chain &chain, const image_buffer &input,
              const filmicrgb_settings &p, bool show)
{
  const float threshold
      = p.gray () * std::exp2 (p.white_point_source + p.reconstruct_threshold);
  const float feather = std::exp2 (12 / p.reconstruct_feather);
  const auto bounds = input.bounds ();
  const auto grid = input.grid ();
  const auto fresh
      = [&] { return chain.allocate (bounds, input.format (), grid); };
  if (show)
    return invoke_image (chain, bounds, input.format (), grid,
                         kernels::filmicrgb_mask, input, feather / threshold,
                         feather);
  const auto clipped = chain.array<int> ({});
  chain.submit (kernels::filmicrgb_clipping, input, feather / threshold,
                feather, clipped);
  chain.read_host (clipped);
  if ((*clipped) () <= 9)
    return input;
  auto mask = chain.allocate (
      bounds, { color_model::none, channel_role::coverage }, grid);
  auto result = fresh ();
  chain.submit<2> (kernels::filmicrgb_inpaint, input, feather / threshold,
                   feather, p.noise_level * std::min (1.f, float (grid.scale)),
                   threshold, int (p.noise_distribution), mask, result);
  const int scales = std::clamp (
      int (std::log2 (
          std::max (1.f, std::max (bounds.width, bounds.height) / 10.f - 1))),
      1, 10);
  // at full texture, color and detail the RGB bands telescope to the input.
  // summing them numerically leaves roundoff in black pixels that the
  // following ratio passes amplify
  const bool preserve_rgb = p.reconstruct_structure_vs_texture == 100
                            && p.reconstruct_grey_vs_color == 100
                            && p.reconstruct_bloom_vs_details == 100;
  for (int pass = preserve_rgb ? 1 : 0; pass <= p.high_quality_reconstruction;
       ++pass)
    {
      auto detail = pass == 0
                        ? result
                        : invoke_image (chain, bounds, input.format (), grid,
                                        kernels::filmicrgb_ratios, result);
      for (int level = 0; level < scales; ++level)
        {
          auto low = fresh (), next = fresh ();
          chain.submit<2> (
              kernels::filmicrgb_wavelet, detail, mask, result, 1 << level,
              int (level + 1 == scales), int (pass != 0),
              .5f + p.reconstruct_structure_vs_texture / 200,
              .5f + p.reconstruct_grey_vs_color / 200,
              .5f + p.reconstruct_bloom_vs_details / 200, low, next);
          result = std::move (next);
          detail = std::move (low);
        }
    }
  return result;
}

image_buffer
filmicrgb (device_chain &chain, const image_buffer &input,
           const filmicrgb_settings &p, const operation_context &context)
{
  const bool show = context.view && context.view->as<filmicrgb_view> ().mask;
  const auto source = p.enable_highlight_reconstruction || show
                          ? _reconstruct (chain, input, p, show)
                          : input;
  if (show)
    return source;
  const auto c = prepare_filmic (p);
  const float gray = p.gray (), black = p.black_point_source,
              range = p.white_point_source - black;
  const int toe = p.shadows == filmic_curve::safe,
            shoulder = p.highlights == filmic_curve::safe;
  const auto &m = working_profile (context.working).to_xyz;
  const float saturation = p.saturation / 100;
  if (p.version < filmic_science::v6)
    {
      const float left = std::max (c.toe, 1e-6f) / 3,
                  right = std::max (1 - c.shoulder, 1e-6f) / 3;
      return invoke_image (
          chain, input.bounds (), input.format (), input.grid (),
          kernels::filmicrgb_legacy, source, gray, black, range,
          p.output_power, c.toe, c.shoulder, toe, shoulder, c.slope,
          c.intercept, c.a[0], c.a[1], c.b[0], c.b[1], 2 * saturation + 1,
          left * left, right * right, int (p.version == filmic_science::v3),
          int (p.version == filmic_science::v5), int (p.preserve_color), m[1],
          m[4], m[7]);
    }
  // XYZ D50 to CIE 2006 LMS through CAT16, common/gamut_mapping.h:157
  constexpr cmsMAT3 cat{ { { { .989466254, -.0400304626, .0440530317 } },
                           { { -.00540518733, 1.00666069, -.00175551955 } },
                           { { -.000403920992, .015076803, 1.30210211 } } } };
  constexpr cmsMAT3 lms{ { { { .257085, .859943, -.031061 } },
                           { { -.394427, 1.1758, .106423 } },
                           { { .064856, -.07625, .559067 } } } };
  const auto cones = product (lms, cat);
  // a matrixless profile uses the sRGB gamut for filmic only
  // (filmicrgb.c:2091)
  const auto output = delivery_primaries (*context.delivery)
                          .value_or (gamut_profile (color_gamut::srgb));
  const auto pipe = product (cones, matrix_of (m)),
             target = product (cones, matrix_of (output.to_xyz));
  const auto a = columns (pipe), b = columns (inverse (pipe)),
             d = columns (target), e = columns (inverse (target));
  const bool mix = p.version == filmic_science::v7;
  return invoke_image (
      chain, input.bounds (), input.format (), input.grid (),
      kernels::filmicrgb, source, gray, black, range, p.output_power, c.toe,
      c.shoulder, toe, shoulder, c.slope, c.intercept, c.a[0], c.a[1], c.b[0],
      c.b[1], saturation, gray * std::exp2 (black),
      gray * std::exp2 (p.white_point_source), c.black, c.white, int (mix),
      a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], b[0], b[1], b[2],
      b[3], b[4], b[5], b[6], b[7], b[8], d[0], d[1], d[2], d[3], d[4], d[5],
      d[6], d[7], d[8], e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7], e[8],
      int (mix ? filmic_norm::maximum : p.preserve_color), m[1], m[4], m[7]);
}
}
