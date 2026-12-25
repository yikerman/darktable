/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/bilateral_grid.h"
#include "kernels/gaussian_lab.h"
#include "kernels/lowpass.h"
#include "runtime/bilateral.h"
#include "runtime/gaussian.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
lowpass (device_chain &chain, const image_buffer &input,
         const operation_context &context)
{
  const auto &p = context.params;
  const auto area = input.bounds (), frame = context.domain;
  const auto scale = input.grid ().scale;
  const float radius = p.get ("radius");
  const int unbound = p.get<bool> ("unbound");
  auto base = chain.allocate (area, input.format (), input.grid ());
  if (p.get<std::int32_t> ("algorithm") == 0)
    {
      if (area != frame)
        throw std::invalid_argument ("gaussian blur requires the whole frame");
      const auto k = gaussian_coefficients (radius * scale,
                                            p.get<std::int32_t> ("order"));
      chain.submit (kernels::gaussian_lab, input, k[0], k[1], k[2], k[3], k[4],
                    k[5], k[6], k[7], unbound, base);
    }
  else
    {
      const bilateral_grid g ({ frame.width, frame.height, scale }, radius,
                              100);
      const auto dx = area.x - frame.x, dy = area.y - frame.y;
      chain.submit (kernels::bilateral_grid, input, g.extent (dx, area.width),
                    g.extent (dy, area.height), g.depth, g.sigma, g.spatial,
                    g.range, g.gain (-1), dx, dy, 0, base);
    }
  auto out = chain.allocate (area, input.format (), input.grid ());
  chain.submit (kernels::lowpass, input, base, p.get ("contrast"),
                p.get ("brightness"), p.get ("saturation"), unbound, out);
  return out;
}
}
