/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/bilateral_grid.h"
#include "kernels/gaussian_lab.h"
#include "kernels/shadhi.h"
#include "ops/shadhi/settings.h"
#include "runtime/bilateral.h"
#include "runtime/gaussian.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
shadhi (device_chain &chain, const image_buffer &input,
        const shadhi_settings &p, const operation_context &context)
{
  const bool tones = p.adjusts_tones ();
  if (!tones && p.whitepoint == 0)
    return input;

  const auto area = input.bounds ();
  const auto grid = input.grid ();
  const bool gaussian = p.algorithm == shadhi_filter::gaussian;
  auto base = input;
  if (tones)
    {
      const pixel_rect frame = context.frame.bounds;
      base = chain.allocate (area, input.format (), grid);
      if (gaussian)
        {
          if (area != frame)
            throw std::invalid_argument (
                "gaussian blur requires the whole frame");
          const auto k = gaussian_coefficients (p.radius * grid.scale);
          chain.submit (kernels::gaussian_lab, input, k[0], k[1], k[2], k[3],
                        k[4], k[5], k[6], k[7], 1, base);
        }
      else
        {
          const bilateral_grid g (context.frame, p.radius, 100);
          const int dx = area.x - frame.x, dy = area.y - frame.y;
          chain.submit (kernels::bilateral_grid, input,
                        g.extent (dx, area.width), g.extent (dy, area.height),
                        g.depth, g.sigma, g.spatial, g.range, g.gain (-1), dx,
                        dy, 0, base);
        }
    }

  const float shadows = p.shadows / 50.f, highlights = -p.highlights / 50.f;
  const float whitepoint = 1.f - p.whitepoint / 100.f;
  const float compress = std::min (p.compress / 100.f, .99f);
  const float shadows_color = p.shadows_ccorrect / 100.f;
  const float highlights_color = p.highlights_ccorrect / 100.f;
  auto out = chain.allocate (area, input.format (), grid);
  chain.submit (
      kernels::shadhi, input, base, highlights, shadows, whitepoint, compress,
      highlights < 0 ? highlights_color : 1.f - highlights_color,
      shadows < 0 ? 1.f - shadows_color : shadows_color, int (gaussian), out);
  return out;
}
}
