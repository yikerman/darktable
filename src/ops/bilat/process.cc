/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/bilat_expand.h"
#include "kernels/bilat_finish.h"
#include "kernels/bilat_reduce.h"
#include "kernels/bilat_start.h"
#include "kernels/bilateral_grid.h"
#include "kernels/copy_window.h"
#include "ops/bilat/pyramid.h"
#include "ops/bilat/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
bilat (device_chain &chain, const image_buffer &input, const bilat_settings &p,
       const operation_context &context)
{
  const auto area = input.bounds ();
  auto output = chain.allocate (area, input.format (), input.grid ());
  const float detail = p.detail - 1;
  if (p.mode == bilat_mode::grid)
    {
      const auto frame = context.frame.bounds;
      const auto g = local_contrast_grid (context.frame, p.sigma_s, p.sigma_r);
      const int dx = area.x - frame.x, dy = area.y - frame.y;
      chain.submit (kernels::bilateral_grid, input, g.extent (dx, area.width),
                    g.extent (dy, area.height), g.depth, g.sigma, g.spatial,
                    g.range, g.gain (detail), dx, dy, 0, output);
      return output;
    }

  const laplacian_pyramid pyramid{ context.frame.bounds };
  const int last = pyramid.levels ();
  if (last == 0)
    {
      chain.submit (kernels::copy_window, input, 0, 0, output);
      return output;
    }
  const auto allocate = [&] (pixel_rect r, int channels)
    {
      auto data = chain.array<float> ({ r.width, r.height, channels });
      data->set_min (r.x, r.y, 0);
      return data;
    };
  using plane = decltype (allocate (area, 1));
  std::vector<plane> fine (last + 1), base (last + 1);
  fine[1] = allocate (pyramid.gaussian (1), pyramid_channels);
  chain.submit (kernels::bilat_start, input, p.midtone, p.sigma_s, p.sigma_r,
                detail, fine[1]);
  for (int l = 2; l <= last; ++l)
    {
      fine[l] = allocate (pyramid.gaussian (l), pyramid_channels);
      chain.submit (kernels::bilat_reduce, fine[l - 1], fine[l]);
    }

  base[last] = fine[last];
  for (int l = last - 1; l > 0; --l)
    {
      base[l] = allocate (pyramid.reconstruction (l), 1);
      const auto r = pyramid.expandable (l);
      chain.submit (kernels::bilat_expand, fine[l], fine[l + 1], base[l + 1],
                    r.x, r.y, r.x + r.width - 1, r.y + r.height - 1, base[l]);
    }
  chain.submit (kernels::bilat_finish, input, fine[1], base[1], p.midtone,
                p.sigma_s, p.sigma_r, detail, output);
  return output;
}
}
