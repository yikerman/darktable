/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/censorize.h"
#include "kernels/censorize_blur.h"
#include "ops/censorize/settings.h"
#include "runtime/gaussian.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
censorize (device_chain &chain, const image_buffer &input,
           const censorize_settings &p, const operation_context &context)
{
  const auto [x, y, width, height] = context.frame.bounds;
  const double scale = context.frame.scale;
  const int radius = p.block_radius (scale, std::max (width, height));
  const float noise = p.noise * std::min (scale, 1.);
  const auto pass
      = [&] (const image_buffer &in, double sigma, int block, float amount)
    {
      if (sigma == 0 && block == 0 && amount == 0)
        return in;
      auto out = chain.allocate (in.bounds (), in.format (), in.grid ());
      if (sigma > 0)
        {
          const auto k = gaussian_coefficients (sigma);
          chain.submit (kernels::censorize_blur, in, x, y, x + width - 1,
                        y + height - 1, block, amount, k[0], k[1], k[2], k[3],
                        k[4], k[5], k[6], k[7], out);
        }
      else
        chain.submit (kernels::censorize, in, x, y, x + width - 1,
                      y + height - 1, block, amount, out);
      return out;
    };

  const double before = p.radius_1 * scale, after = p.radius_2 * scale;
  if (after == 0)
    return pass (input, before, radius, noise);
  return pass (pass (input, before, radius, 0), after, 0, noise);
}
}
