/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "dt_hl_mapping_distribution_cpu.h"
#include "dt_hl_mapping_iteration_cpu.h"
#include "kernels/colormapping.h"
#include "kernels/colormapping_smooth.h"
#include "kernels/copy_window.h"
#include "runtime/operation.h"
#include "settings.h"

#include <algorithm>
#include <random>

namespace dt::ops
{
using table = Halide::Runtime::Buffer<float>;

mapping_palette
acquire_palette (const image_buffer &lab, int count, std::stop_token stop)
{
  if (lab.format ().model != color_model::lab || count < 1
      || count > mapping_palette::limit)
    throw std::invalid_argument ("invalid color mapping input");
  check_canceled (stop);
  mapping_palette result;
  table cdf (result.cdf.data (), result.bins), extremes (4);
  if (dt_hl_mapping_distribution_cpu (lab.raw (), cdf, extremes))
    throw std::runtime_error ("color mapping histogram failed");

  table current (5, result.limit), next (5, result.limit);
  // repeatable acquisition independent of thread count and other edits
  std::minstd_rand stream;
  current.fill (0);
  for (int k = 0; k < count; ++k)
    for (int c = 0; c < 2; ++c)
      {
        const float low = -extremes (2 * c), high = extremes (2 * c + 1);
        current (c, k)
            = .9f
              * (low
                 + (high - low) * (float (stream ()) / float (stream.max ())));
      }
  for (int iteration = 0; iteration < 40; ++iteration)
    {
      check_canceled (stop);
      if (dt_hl_mapping_iteration_cpu (lab.raw (), current, count, next))
        throw std::runtime_error ("color mapping clustering failed");
      bool stable = true;
      for (int k = 0; k < count; ++k)
        stable
            &= current (0, k) == next (0, k) && current (1, k) == next (1, k);
      std::swap (current, next);
      if (stable)
        break;
    }
  result.clusters.resize (count);
  for (int k = 0; k < count; ++k)
    if (current (2, k) > 0 && current (3, k) > 0)
      result.clusters[k] = { current (0, k), current (1, k), current (2, k),
                             current (3, k), current (4, k) };
  std::ranges::stable_sort (result.clusters, {}, &mapping_cluster::weight);
  return result;
}

static std::shared_ptr<table>
_histogram (const colormapping_settings &p)
{
  constexpr int bins = mapping_palette::bins;
  auto result = std::make_shared<table> (bins);
  // the first 32 ranks keep their own lightness. the inverse starts at bin 31
  int inverse = 31;
  for (int k = 0; k < bins; ++k)
    {
      const float rank = p.target.cdf[k];
      while (p.source.cdf[inverse] < rank && rank > 31)
        ++inverse;
      (*result) (k) = (rank <= 31 ? rank : inverse) * (100.f / bins);
    }
  return result;
}

static std::shared_ptr<table>
_mapping (const colormapping_settings &p)
{
  auto result = std::make_shared<table> (6, mapping_palette::limit);
  result->fill (0);
  const float dominance = p.dominance / 100.f;
  for (int k = 0; k < p.n; ++k)
    {
      const auto &t = p.target.clusters[k];
      const auto &s = *std::ranges::min_element (
          p.source.clusters, {},
          [&] (const mapping_cluster &v)
            {
              const float da = v.a - t.a, db = v.b - t.b,
                          dw = v.weight - t.weight;
              return (da * da + db * db) * (1.f - dominance)
                     + 10000.f * dw * dw * dominance;
            });
      (*result) (0, k) = t.a;
      (*result) (1, k) = t.b;
      (*result) (2, k) = t.sigma_a > 0 ? s.sigma_a / t.sigma_a : 0.f;
      (*result) (3, k) = t.sigma_b > 0 ? s.sigma_b / t.sigma_b : 0.f;
      (*result) (4, k) = s.a;
      (*result) (5, k) = s.b;
    }
  return result;
}

image_buffer
colormapping (device_chain &chain, const image_buffer &input,
              const colormapping_settings &p, const operation_context &context)
{
  const auto area = input.bounds ();
  auto out = chain.allocate (area, input.format (), input.grid ());
  if (!p.active ())
    chain.submit (kernels::copy_window, input, 0, 0, out);
  else if (p.smooth ())
    {
      const auto g = mapping_grid (context.frame);
      const int dx = area.x - g.frame.x, dy = area.y - g.frame.y;
      chain.submit (kernels::colormapping_smooth, input, _histogram (p),
                    _mapping (p), p.n, p.equalization / 100.f,
                    g.extent (dx, area.width), g.extent (dy, area.height),
                    g.depth, g.sigma, g.spatial, g.range, g.gain (-1), dx, dy,
                    out);
    }
  else
    chain.submit (kernels::colormapping, input, _histogram (p), _mapping (p),
                  p.n, p.equalization / 100.f, out);
  return out;
}
}
