/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/blurs_convolve.h"
#include "kernels/blurs_gaussian.h"
#include "ops/blurs/settings.h"
#include "runtime/gaussian.h"
#include "runtime/operation.h"

#include <numbers>
#include <numeric>

namespace dt::ops
{
using table = Halide::Runtime::Buffer<float>;

static std::shared_ptr<table>
_taps (const blurs_settings &p, int radius)
{
  if (p.legacy_radius)
    {
      auto taps = std::make_shared<table> (27);
      int i = 0;
      for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
          {
            (*taps) (i++) = x * radius;
            (*taps) (i++) = y * radius;
            (*taps) (i++) = (x ? .25f : .5f) * (y ? .25f : .5f);
          }
      return taps;
    }
  const int width = 2 * radius + 1;
  const auto shape = blur_shape (p, width, false);
  // normalize before discarding negligible weights, as in blurs.c:411-413,644
  const float norm
      = float (std::accumulate (shape.begin (), shape.end (), 0.));
  if (!norm)
    {
      // a closed aperture gives black, but the device needs a nonempty table
      auto taps = std::make_shared<table> (3);
      taps->fill (0);
      return taps;
    }
  const auto active = [norm] (float value) { return value / norm > 1.e-6f; };
  const int count = int (std::ranges::count_if (shape, active));
  auto taps = std::make_shared<table> (3 * count);
  int i = 0;
  for (int k = 0; k < width * width; ++k)
    if (active (shape[k]))
      {
        (*taps) (i++) = k % width - radius;
        (*taps) (i++) = k / width - radius;
        (*taps) (i++) = shape[k] / norm;
      }
  return taps;
}

image_buffer
blurs (device_chain &chain, const image_buffer &input, const blurs_settings &p,
       const operation_context &context)
{
  const int radius = p.reach (context.frame.scale);
  auto out = chain.allocate (input.bounds (), input.format (), input.grid ());
  if (p.type == blur_type::gaussian)
    {
      if (input.bounds () != pixel_rect (context.frame.bounds))
        throw std::invalid_argument ("gaussian blur requires the whole frame");
      const auto k
          = gaussian_coefficients ((radius - 1) / (2 * std::numbers::sqrt2));
      chain.submit (kernels::blurs_gaussian, input, k[0], k[1], k[2], k[3],
                    k[4], k[5], k[6], k[7], out);
    }
  else
    chain.submit (kernels::blurs_convolve, input, _taps (p, radius), out);
  return out;
}
}
