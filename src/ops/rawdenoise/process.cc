/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/rawdenoise_bayer.h"
#include "kernels/rawdenoise_scatter.h"
#include "kernels/rawdenoise_wavelet.h"
#include "kernels/rawdenoise_xtrans.h"
#include "ops/rawdenoise/settings.h"
#include "runtime/mosaic.h"
#include "runtime/operation.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
static float
_force (float y)
{
  // equally spaced knots are sampled exactly, then quantized by
  // CurveDataSample
  const float value
      = std::round (std::clamp (y, 0.f, 1.f) * 65535.f) / 32768.f;
  const float square = value * value;
  return square * square;
}

image_buffer
rawdenoise (device_chain &chain, const image_buffer &input,
            const rawdenoise_settings &p, const operation_context &context)
{
  const auto r = input.bounds ();
  const auto &facts = *context.frame.facts;
  const bool fuji = facts.xtrans.has_value ();
  if (p.threshold == 0 || (fuji && (r.width < 6 || r.height < 6)))
    return input;
  const mosaic_pattern pattern (facts);
  const auto [d, e, f] = pattern.words;
  auto output = chain.allocate (r, input.format (), input.grid ());
  constexpr std::array noise{ .8002f, .2735f, .1202f, .0585f, .0291f };
  for (int plane = 0; plane < (fuji ? 3 : 4); ++plane)
    {
      const int dx = plane >> 1, dy = plane & 1;
      const int w = fuji ? r.width : (r.width + 1 - dx) / 2;
      const int h = fuji ? r.height : (r.height + 1 - dy) / 2;
      if (!w || !h)
        continue;
      auto current = chain.array<float> ({ w, h, 2 });
      auto next = chain.array<float> ({ w, h, 2 });
      current->set_min (r.x, r.y, 0);
      next->set_min (r.x, r.y, 0);
      if (fuji)
        chain.submit (kernels::rawdenoise_xtrans, input, pattern.filters, d, e,
                      f, plane, current);
      else
        chain.submit (kernels::rawdenoise_bayer, input, plane, current);
      const int color = fuji ? plane : facts.cfa.at (r.x + dx, r.y + dy);
      const auto &channel = p.bands[color == 3 ? 2 : color + 1];
      for (int level = 0; level < 5; ++level)
        {
          const int band = 4 - level;
          const float threshold = noise[level] * _force (p.bands[0][band])
                                  * _force (channel[band]) * p.threshold;
          chain.reuse (next);
          chain.submit (kernels::rawdenoise_wavelet, current, 1 << level,
                        threshold, next);
          std::swap (current, next);
        }
      chain.reuse (output);
      chain.submit (kernels::rawdenoise_scatter, current, pattern.filters, d,
                    e, f, plane, output);
    }
  return output;
}
}
