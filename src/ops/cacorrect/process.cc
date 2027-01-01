/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/cacorrect_analyze.h"
#include "kernels/cacorrect_apply.h"
#include "kernels/cacorrect_avoidshift.h"
#include "ops/cacorrect/fit.h"
#include "ops/cacorrect/settings.h"
#include "runtime/gaussian.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
cacorrect (device_chain &chain, const image_buffer &input,
           const cacorrect_settings &p, const operation_context &context)
{
  const auto &facts = *context.frame.facts;
  const auto grid = ca_grid::for_frame (context.frame);
  if (!grid)
    return input;
  const auto area = grid->sensor;
  pre (input.bounds () == area);
  const auto filters = facts.cfa.filters ();
  const auto &g = context.saturation;
  const float scale = std::max ({ 1.f, g[0], g[1], g[2] });
  const pixel_rect padded{ area.x - 4, area.y - 4, area.width + 8,
                           area.height + 8 };
  const auto residual
      = chain.allocate (padded, input.format (), input.grid ());
  const auto stats = chain.array<float> ({ 12, grid->width, grid->height });
  std::array<std::optional<image_buffer>, 2> buffers;
  const auto destination = [&] (int pass)
    {
      auto &next = buffers[pass % 2];
      if (next)
        chain.reuse (*next);
      else
        next = chain.allocate (area, input.format (), input.grid ());
      return *next;
    };
  auto current = input;
  ca_fit fit{ .legacy_fit = p.legacy_fit };
  const int passes = 1 + int (p.iterations);
  for (int i = 0; i < passes; ++i)
    {
      if (i)
        {
          chain.reuse (residual);
          chain.reuse (stats);
        }
      chain.submit<2> (kernels::cacorrect_analyze, current, filters,
                       1.f / scale, residual, stats);
      chain.read_host (stats);
      auto shifts = std::make_shared<Halide::Runtime::Buffer<float>> (
          4, grid->width, grid->height);
      if (!fit.fit (
              *grid,
              ca_fit::statistics (stats->data (), grid->height, grid->width),
              ca_fit::field (shifts->data (), grid->height, grid->width)))
        return current;
      auto next = destination (i);
      chain.submit (kernels::cacorrect_apply, current, residual, shifts,
                    filters, scale, next);
      current = next;
    }
  if (!p.avoidshift || context.purpose == render_purpose::preview)
    return current;
  const auto k = gaussian_coefficients (30);
  auto output = destination (passes);
  chain.submit (kernels::cacorrect_avoidshift, input, current, filters, k[0],
                k[1], k[2], k[3], k[4], k[5], k[6], k[7], output);
  return output;
}
}
