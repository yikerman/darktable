/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/basecurve_blend.h"
#include "kernels/basecurve_channels.h"
#include "kernels/basecurve_features.h"
#include "kernels/basecurve_norm.h"
#include "kernels/basecurve_reconstruct.h"
#include "kernels/basecurve_reduce.h"
#include "runtime/operation.h"
#include "runtime/point.h"
#include "settings.h"

namespace dt::ops
{
static image_buffer
_reduce (device_chain &chain, const image_buffer &image)
{
  auto bounds = image.bounds ();
  bounds.width = (bounds.width + 1) / 2;
  bounds.height = (bounds.height + 1) / 2;
  return invoke_image (chain, bounds, image.format (), image.grid (),
                       kernels::basecurve_reduce, image);
}

image_buffer
basecurve (device_chain &chain, const image_buffer &input,
           const basecurve_settings &p, const operation_context &ctx)
{
  auto table = std::make_shared<Halide::Runtime::Buffer<float>> (65536);
  const std::span<float> values (table->data (), 65536);
  sample_curve (p.points, p.method, values);
  const auto [a, b, c] = curve_fit (values, p.points.back ().x);
  const auto &m = working_profile (ctx.working).to_xyz;
  const auto expose = [&] (float gain)
    {
      auto out
          = chain.allocate (input.bounds (), input.format (), input.grid ());
      if (p.preserve_colors)
        chain.submit (kernels::basecurve_norm, input, table, a, b, c, gain,
                      p.preserve_colors, m[1], m[4], m[7], out);
      else
        chain.submit (kernels::basecurve_channels, input, table, a, b, c, gain,
                      out);
      return out;
    };
  if (!p.exposure_fusion)
    return expose (1);
  const int levels = fusion_levels (ctx.frame);
  std::vector<image_buffer> bands;
  bands.reserve (levels);
  const float offset
      = p.exposure_stops * p.exposure_fusion * (p.exposure_bias - 1) / 2;
  for (int e = 0; e <= p.exposure_fusion; ++e)
    {
      auto fine = expose (std::exp2 (e * p.exposure_stops + offset));
      // contrast needs a reduced image even when the base is the only level
      fine = invoke_image (chain, fine.bounds (), fine.format (), fine.grid (),
                           kernels::basecurve_features, fine,
                           _reduce (chain, fine));
      for (int k = 0; k < levels; ++k)
        {
          const bool base = k == levels - 1;
          auto coarse = base ? fine : _reduce (chain, fine);
          auto combined = invoke_image (chain, fine.bounds (), fine.format (),
                                        fine.grid (), kernels::basecurve_blend,
                                        fine, coarse, e ? bands[k] : fine,
                                        int (base), int (e == 0));
          if (e)
            bands[k] = std::move (combined);
          else
            bands.push_back (std::move (combined));
          fine = std::move (coarse);
        }
    }
  auto result = bands.back ();
  for (int k = levels - 1; k >= 0; --k)
    {
      const auto &band = bands[k];
      result = invoke_image (chain, band.bounds (), band.format (),
                             band.grid (), kernels::basecurve_reconstruct,
                             band, result, k ? band : input,
                             int (k == levels - 1), int (k == 0));
    }
  return result;
}
}
