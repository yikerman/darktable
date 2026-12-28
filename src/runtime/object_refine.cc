/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/object_refine.h"
#include "dt_hl_copy_window_cpu.h"
#include "kernels/object_bilateral.h"
#include "kernels/object_bilateral_slice.h"
#include "kernels/object_bilateral_splat.h"
#include "kernels/object_blur.h"
#include "kernels/object_posterior.h"
#include "kernels/object_spatial.h"
#include "kernels/object_spatial_slice.h"
#include "kernels/object_spatial_splat.h"
#include "runtime/lattice_filter.h"

namespace dt::masks
{
namespace
{
// binary mean-field updates reuse the two fixed neighborhoods. only the
// probabilities being propagated change (common/densecrf.cc:202-237)
image_buffer
_tile (device_chain &chain, const image_buffer &prior,
       const sample_buffer<std::uint8_t> &guide, boundary_settings settings)
{
  const auto area = prior.bounds ();
  lattice_filter<2, 2> spatial (chain, area);
  lattice_filter<5, 2> bilateral (chain, area);
  auto project = [&] (auto &filter, const auto &kernel)
    {
      chain.submit<2> (kernel, guide, 1.f / settings.sigma_color, filter.keys,
                       filter.weights);
      return filter.topology (chain);
    };
  const auto positions = project (spatial, kernels::object_spatial);
  const auto colors = project (bilateral, kernels::object_bilateral);
  auto current = prior;
  auto message = [&] (auto &filter, const auto &grid, const auto &splat,
                      const auto &slice)
    {
      const auto values
          = filter.filter (chain, current, splat, kernels::object_blur, grid);
      return invoke_image (chain, area, prior.format (), prior.grid (), slice,
                           values, filter.vertices, filter.weights);
    };
  for (int i = 0; i < settings.iterations; ++i)
    {
      auto smooth = message (spatial, positions, kernels::object_spatial_splat,
                             kernels::object_spatial_slice);
      auto edges = message (bilateral, colors, kernels::object_bilateral_splat,
                            kernels::object_bilateral_slice);
      current = invoke_image (chain, area, prior.format (), prior.grid (),
                              kernels::object_posterior, prior, smooth, edges,
                              settings.weight);
    }
  return current;
}
}

image_buffer
refine_boundary (const image_buffer &coverage,
                 const sample_buffer<std::uint8_t> &guide,
                 boundary_settings settings, std::stop_token stop)
{
  if (guide.bounds () != coverage.bounds ()
      || guide.format ().model != color_model::rgb
      || coverage.format ().role != channel_role::coverage
      || settings.iterations < 1 || settings.iterations > 10
      || !(settings.weight >= .5f && settings.weight <= 30)
      || !(settings.sigma_color >= 1.f && settings.sigma_color <= 50.f))
    throw std::invalid_argument ("invalid object boundary inputs");
  check_canceled (stop);
  const auto area = guide.bounds ();
  auto result
      = image_buffer::allocate (area, coverage.format (), coverage.grid ());
  const int halo = settings.iterations * lattice_radius (5.f);
  constexpr int edge = 512;
  for (int y = 0; y < area.height; y += edge)
    for (int x = 0; x < area.width; x += edge)
      {
        const pixel_rect region{ area.x + x, area.y + y,
                                 std::min (edge, area.width - x),
                                 std::min (edge, area.height - y) };
        auto prior = coverage.crop (grown (region, halo, area));
        auto tile
            = run_device (backend::cpu, memory_budget (SIZE_MAX), stop,
                          [&] (device_chain &chain)
                            { return _tile (chain, prior, guide, settings); });
        auto output = result.crop (region);
        if (dt_hl_copy_window_cpu (tile.pixels.raw (), 0, 0, output.raw ()))
          throw std::runtime_error ("object mask assembly failed");
      }
  return result;
}
}
