/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/decoded_image.h"
#include "kernels/dng_gain_map.h"
#include "kernels/rawprepare_gain.h"
#include "kernels/rawprepare_linear.h"
#include "kernels/rawprepare_mosaic.h"
#include "kernels/reorient.h"
#include "kernels/sensor_gains.h"
#include "ops/rawprepare/settings.h"
#include "runtime/mosaic.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
rawprepare (device_chain &chain, const image_buffer &input,
            const rawprepare_settings &p, const operation_context &context)
{
  const auto &facts = *context.frame.facts;
  const auto levels = p.sensor_levels (facts);
  const auto &b = levels.black;
  const float w = levels.effective_white ();
  const auto gains = sensor_gains (p, facts);
  const bool linear = facts.kind () == input_kind::linear_raw;
  const pixel_rect region
      = linear ? grid_map (p.active (facts), facts.exif_orientation)
                     .required (context.window)
                     .value ()
               : pixel_rect (context.window);
  auto output = chain.allocate (region, input.format (), input.grid ());
  if (linear)
    chain.submit (kernels::rawprepare_linear, input, 0, 0, 0, 0, b[0], b[1],
                  b[2], 0.f, (w - b[0]) / gains[0], (w - b[1]) / gains[1],
                  (w - b[2]) / gains[2], 1.f, output);
  else
    chain.submit (kernels::rawprepare_mosaic, input, 0, 0, 0, 0, b[0], b[1],
                  b[2], b[3], w - b[0], w - b[1], w - b[2], w - b[3], output);
  if (const auto &correction = linear ? facts.post_gain : facts.pre_gain;
      p.flat_field && correction)
    {
      const auto &map = *correction;
      using table = Halide::Runtime::Buffer<float>;
      auto weights = std::make_shared<table> (
          table::make_interleaved (const_cast<float *> (map.values.data ()),
                                   map.width, map.height, map.channels));
      auto corrected = chain.allocate (region, input.format (), input.grid ());
      if (linear)
        chain.submit (kernels::dng_gain_map, output, weights, float (region.x),
                      float (region.y), 1.f, float (facts.full.width),
                      float (facts.full.height), map.origin_x, map.origin_y,
                      map.scale_x, map.scale_y, corrected);
      else
        chain.submit (kernels::rawprepare_gain, output, weights,
                      float (facts.full.width), float (facts.full.height),
                      map.origin_x, map.origin_y, map.scale_x, map.scale_y,
                      corrected);
      output = std::move (corrected);
    }
  if (linear)
    {
      const grid_map turn (region, facts.exif_orientation);
      return invoke_image (chain, context.window, context.rgb, input.grid (),
                           kernels::reorient, output, turn.transpose, turn.x0,
                           turn.y0, turn.dx, turn.dy);
    }
  if (gains == std::array{ 1.f, 1.f, 1.f, 1.f })
    return output;
  const mosaic_pattern sites (facts);
  const auto [d, e, f] = sites.words;
  return invoke_image (chain, context.window, output.format (), output.grid (),
                       kernels::sensor_gains, output, sites.filters, d, e, f,
                       gains[0], gains[1], gains[2], gains[3]);
}
}
