/*
    This file is part of darktable,
    Copyright (C) 2021-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/diffuse_decompose.h"
#include "kernels/diffuse_inpaint.h"
#include "kernels/diffuse_pde.h"
#include "runtime/operation.h"
#include "settings.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace dt::ops
{
image_buffer
diffuse (device_chain &chain, const image_buffer &input,
         const diffuse_settings &p, const operation_context &context)
{
  const auto grid = input.grid ();
  const int scales = diffuse_scales (p, grid.scale);
  const int iterations = std::max (1, p.iterations);
  const float zoom = std::max (1., 1. / grid.scale);
  const float regularization = std::pow (10.f, p.regularization) - 1.f;
  const float variance = std::pow (10.f, p.variance_threshold);
  const auto allocate = [&]
    { return chain.allocate (input.bounds (), input.format (), grid); };
  const std::array low{ allocate (), allocate () };
  struct wavelet_band
  {
    image_buffer detail;
    float weight, penalty;
  };
  std::vector<wavelet_band> bands;
  bands.reserve (scales);
  for (int band = 0; band < scales; ++band)
    {
      const float sigma = diffuse_scale_radius (band);
      const float distance = sigma * zoom - p.radius_center;
      const float width_squared = p.radius * float (p.radius);
      bands.push_back ({ allocate (),
                         std::exp (-(distance * distance) / width_squared),
                         regularization * sigma * sigma / 9.f });
    }

  // the finest synthesis writes low[1], which is also the next iteration's
  // input
  const image_buffer *current = &input;
  if (p.threshold > 0.f)
    {
      const auto frame = context.frame.bounds;
      chain.submit (kernels::diffuse_inpaint, input, frame.x, frame.y,
                    frame.width, p.threshold, low[1]);
      current = &low[1];
    }
  for (int iteration = 0; iteration < iterations; ++iteration)
    {
      for (int band = 0; band < scales; ++band)
        {
          const auto &next = low[band % 2];
          chain.reuse (next);
          chain.reuse (bands[band].detail);
          chain.submit<2> (kernels::diffuse_decompose, *current, 1 << band,
                           next, bands[band].detail);
          current = &next;
        }
      for (int band = scales - 1; band >= 0; --band)
        {
          const auto &next = low[(band + 1) % 2];
          chain.reuse (next);
          const float step = .25f * bands[band].weight;
          chain.submit (kernels::diffuse_pde, input, *current,
                        bands[band].detail, 1 << band, p.threshold,
                        bands[band].penalty, variance, p.anisotropy_first,
                        p.anisotropy_second, p.anisotropy_third,
                        p.anisotropy_fourth, step * p.first, step * p.second,
                        step * p.third, step * p.fourth,
                        1.f + bands[band].weight * p.sharpness, next);
          current = &next;
        }
    }
  return low[1];
}
}
