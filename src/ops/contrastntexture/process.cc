/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/contrastntexture.h"
#include "kernels/contrastntexture_level.h"
#include "kernels/contrastntexture_luminance.h"
#include "ops/contrastntexture/settings.h"
#include "runtime/gaussian.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
contrastntexture (device_chain &chain, const image_buffer &input,
                  const contrastntexture_settings &p,
                  const operation_context &context)
{
  const auto area = input.bounds ();
  if (area != pixel_rect (context.frame.bounds))
    throw std::invalid_argument (
        "contrast & texture requires the whole frame");

  const auto *view
      = context.view ? &context.view->as<contrastntexture_view> () : nullptr;
  const texture_pyramid pyramid (std::max (area.width, area.height),
                                 p.base_detail_level, context.frame.scale);
  const float pivot = std::log2 (.1845f + pyramid.noise (0, p.noise_bias));
  const float feathering = .2f * std::exp2 (-p.halo_control);
  const auto level = [&]
    {
      auto layer = chain.array<float> ({ area.width, area.height, 2 });
      layer->set_min (area.x, area.y, 0);
      return layer;
    };
  auto current = level (), next = level ();
  float noise = pyramid.noise (pyramid.last, p.noise_bias);
  chain.submit (kernels::contrastntexture_luminance, input, noise, current);
  for (int i = pyramid.last; i >= 0; --i)
    {
      const auto k
          = gaussian_coefficients (.375 * std::ldexp (pyramid.diameter, -i));
      const float next_noise = i ? pyramid.noise (i - 1, p.noise_bias) : noise;
      if (i < pyramid.last)
        chain.reuse (next);
      chain.submit (kernels::contrastntexture_level, current, k[0], k[1], k[2],
                    k[3], k[4], k[5], k[6], k[7], pivot, feathering,
                    pyramid.gain (i, p, view), noise * noise,
                    noise - next_noise, next);
      std::swap (current, next);
      noise = next_noise;
    }

  const float shadows = std::exp2 (-p.gain_shadows),
              highlights = std::exp2 (p.gain_highlights);
  constexpr float width = .3f;
  const float curvature = (highlights - shadows) / (4 * width);
  auto out = chain.allocate (area, input.format (), input.grid ());
  chain.submit (kernels::contrastntexture, input, current, pivot, width,
                curvature, shadows, highlights, int (view != nullptr),
                int (view && view->band == texture_band::lowpass), out);
  return out;
}
}
