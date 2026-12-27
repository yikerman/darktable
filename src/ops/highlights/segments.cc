/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/highlights/segments.h"
#include "kernels/highlights_blur.h"
#include "kernels/highlights_candidates.h"
#include "kernels/highlights_combine.h"
#include "kernels/highlights_display.h"
#include "kernels/highlights_distance.h"
#include "kernels/highlights_initial.h"
#include "kernels/highlights_luminance.h"
#include "kernels/highlights_paste.h"
#include "kernels/highlights_planes.h"
#include "kernels/highlights_render.h"
#include "kernels/highlights_ring.h"
#include "kernels/highlights_smooth.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
namespace
{
using labels = Halide::Runtime::Buffer<std::uint32_t>;
using radii = Halide::Runtime::Buffer<float>;
constexpr std::uint32_t border = 0x40000;

struct component
{
  int left, right, top, bottom;

  void
  include (int x, int y)
  {
    left = std::min (left, x);
    right = std::max (right, x);
    top = std::min (top, y);
    bottom = std::max (bottom, y);
  }

  pixel_rect
  patch (int width, int height) const
  {
    const int x = std::max (1, left - 1), y = std::max (1, top - 1);
    return { x, y, std::min (width - 1, right + 2) - x,
             std::min (height - 1, bottom + 2) - y };
  }
};

// four-connected components in raster order. the first component reaching a
// clear cell owns that part of its rim. ids 0 and 1 have no candidate
std::vector<component>
_components (labels &cells, int channel, int slots)
{
  const int w = cells.width (), h = cells.height ();
  auto *data = cells.data () + w * h * channel;
  std::vector<component> groups (2);
  std::vector<int> queue;
  queue.reserve (w * h);
  for (int seed = 0; seed < w * h && int (groups.size ()) < slots - 2; ++seed)
    {
      if (data[seed] != 1)
        continue;
      const auto id = std::uint32_t (groups.size ());
      const int x = seed % w, y = seed / w;
      component box{ x, x, y, y };
      data[seed] = id;
      queue.assign (1, seed);
      for (std::size_t i = 0; i < queue.size (); ++i)
        {
          const int at = queue[i];
          for (const int other : { at - 1, at + 1, at - w, at + w })
            if (data[other] == 1)
              {
                data[other] = id;
                queue.push_back (other);
              }
        }
      if (queue.size () < 4)
        {
          for (int at : queue)
            data[at] = 0;
          continue;
        }
      for (const int at : queue)
        {
          box.include (at % w, at / w);
          for (const int other : { at - 1, at + 1, at - w, at + w })
            if (data[other] == 0 && other % w > 2 && other % w < w - 3
                && other / w > 2 && other / w < h - 3)
              {
                data[other] = id | border;
                box.include (other % w, other / w);
              }
        }
      groups.push_back (box);
    }
  return groups;
}

float
_attenuation (rebuild mode, float depth)
{
  using enum rebuild;
  if (mode == generic || mode == flat_generic)
    return std::min (1.7f, .9f + 3.f / depth);
  return mode == small || mode == flat_small ? 1.7f : 1.f;
}

constexpr sample_format plane{ color_model::none, channel_role::coverage };

image_buffer
_recover (device_chain &chain, const highlights_settings &p, int closing,
          const image_buffer &distance, const std::shared_ptr<labels> &ids,
          const std::vector<component> &all,
          const std::shared_ptr<radii> &depths, image_buffer gradient)
{
  const auto area = distance.bounds ();
  for (std::uint32_t id = 2; id < all.size (); ++id)
    {
      const float depth = (*depths) (id);
      if (depth <= 2)
        continue;
      const auto box = all[id].patch (area.width, area.height);
      const float attenuation = _attenuation (p.recovery, depth);
      auto a = chain.allocate (box, plane), b = chain.allocate (box, plane);
      auto current = gradient;
      float ring = 1.5f;
      while (ring < depth)
        {
          chain.reuse (a);
          chain.submit (kernels::highlights_ring, current, distance, ids, id,
                        ring, attenuation, a);
          current = a;
          std::swap (a, b);
          ring += 1.5f;
        }
      const int radius = ring > 4 ? std::min (15, int (ring)) : 0;
      chain.reuse (a);
      chain.submit (kernels::highlights_smooth, current, ids, id, radius,
                    attenuation - .1f * closing, a);
      chain.reuse (gradient);
      chain.submit (kernels::highlights_paste, a, ids, id, gradient);
    }
  return invoke_image (chain, area, plane, {}, kernels::highlights_blur, ids,
                       depths, p.noise_level, gradient);
}
}

image_buffer
highlight_segments (device_chain &chain, const image_buffer &input,
                    const image_buffer &opposed, const mosaic_pattern &sensor,
                    const sensor_levels &g, const highlights_settings &p,
                    float clip, highlight_mask mask)
{
  const auto area = input.bounds ();
  const auto extent = [] (int n) { return std::max (4, (n / 3 + 1) & ~1); };
  const int w = extent (area.width), h = extent (area.height);
  const pixel_rect grid{ 0, 0, w, h };
  const auto [a, b, c] = sensor.words;
  const float r = std::max (.1f, clip) * g[0],
              green = std::max (.1f, clip) * g[1],
              blue = std::max (.1f, clip) * g[2];
  const float cr = std::cbrt (r), cg = std::cbrt (green),
              cb = std::cbrt (blue);
  auto planes = chain.array<float> ({ w, h, 3 });
  auto counts = chain.array<std::int32_t> ({ 1, 1, 2 });
  chain.submit<2> (kernels::highlights_planes, opposed, sensor.filters, a, b,
                   c, 1.f, 1.f, 1.f, cr, cg, cb, planes, counts);
  chain.read_host (counts);
  const bool display = mask != highlight_mask::off;
  if (!display && (*counts) (0, 0, 0) < 20)
    return opposed;

  const int closing = p.recovery == rebuild::flat_small
                              || p.recovery == rebuild::flat_large
                              || p.recovery == rebuild::flat_generic
                          ? 2
                          : 0;
  const auto cells = chain.array<std::uint32_t> ({ w, h, 4 });
  chain.submit (kernels::highlights_combine, planes, cr, cg, cb, p.combine,
                closing, cells);
  chain.read_host (cells);
  const auto ids = std::make_shared<labels> (cells->copy ());
  const int slots = std::clamp<std::int64_t> (
      std::int64_t (area.width) * area.height / 4000, 256, border - 2);
  int size = 2;
  for (int k = 0; k < 3; ++k)
    size = std::max (size, int (_components (*ids, k, slots).size ()));
  const bool recover = p.recovery != rebuild::off && p.strength > 0
                       && (*counts) (0, 0, 1) > 0;
  const auto all
      = recover ? _components (*ids, 3, slots) : std::vector<component>{};
  auto candidates = chain.array<float> ({ size, 4, 3 });
  chain.submit (kernels::highlights_candidates, planes, ids, cr, cg, cb,
                p.candidating, candidates);

  float strength = 0;
  auto distance = opposed, gradient = opposed, light = opposed;
  if (recover || display)
    light
        = invoke_image (chain, grid, plane, {}, kernels::highlights_luminance,
                        input, sensor.filters, a, b, c, r, green, blue, 1.f,
                        1.f, 1.f, ids, candidates, planes, g[0], g[1], g[2]);
  if (recover)
    {
      int radius = 0;
      for (const auto &group : all)
        radius = std::max (
            radius,
            (std::min (group.right - group.left, group.bottom - group.top) + 2)
                / 2);
      distance = chain.allocate (grid, plane);
      auto depths = chain.array<float> ({ int (all.size ()) });
      chain.submit<2> (kernels::highlights_distance, cells, radius, ids,
                       distance, depths);
      chain.read_host (depths);
      gradient = distance;
      if (std::ranges::max (std::span (depths->data (), all.size ())) > 3.f)
        {
          auto initial = invoke_image (chain, grid, plane, {},
                                       kernels::highlights_initial, light,
                                       distance, planes);
          gradient = _recover (chain, p, closing, distance, ids, all, depths,
                               initial);
          strength = p.strength;
        }
    }
  if (display)
    return invoke_image (chain, area, input.format (), input.grid (),
                         kernels::highlights_display, input, sensor.filters, a,
                         b, c, ids, candidates, light, gradient, int (mask),
                         strength);
  return invoke_image (chain, area, input.format (), input.grid (),
                       kernels::highlights_render, input, sensor.filters, a, b,
                       c, r, green, blue, 1.f, 1.f, 1.f, ids, candidates,
                       opposed, distance, gradient, strength, 2.f + closing);
}
}
