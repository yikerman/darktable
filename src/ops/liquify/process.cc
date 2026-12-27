/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/liquify.h"
#include "kernels/liquify_map.h"
#include "runtime/operation.h"
#include "runtime/spatial.h"
#include "settings.h"

#include <numeric>

namespace dt::ops
{
image_buffer
liquify (device_chain &chain, const image_buffer &input,
         const liquify_settings &p, const operation_context &context)
{
  const auto r = context.window;
  const auto stamps = warp_map (p, context.frame.bounds, r);
  if (stamps.empty ())
    return window_of (chain, input, r);
  constexpr int side = 64;
  const int nx = (r.width + side - 1) / side,
            ny = (r.height + side - 1) / side;
  std::vector<int> offsets (nx * ny + 1);
  const auto tiles = [&] (const warp_stamp &s, const auto &visit)
    {
      const std::int64_t x = std::int64_t (s.x) - r.x,
                         y = std::int64_t (s.y) - r.y;
      const int right
          = std::min<std::int64_t> (r.width - 1, x + s.radius) / side;
      const int bottom
          = std::min<std::int64_t> (r.height - 1, y + s.radius) / side;
      for (int j = std::max<std::int64_t> (0, y - s.radius) / side;
           j <= bottom; ++j)
        for (int i = std::max<std::int64_t> (0, x - s.radius) / side;
             i <= right; ++i)
          visit (j * nx + i);
    };
  std::size_t words = 0, entries = offsets.size ();
  for (const auto &s : stamps)
    {
      words += 7 + s.length ();
      tiles (s,
             [&] (int tile)
               {
                 ++offsets[tile + 1];
                 ++entries;
               });
      if (std::max (words, entries) > INT_MAX / sizeof (float))
        throw std::length_error ("liquify map too large");
    }
  offsets.front () = int (offsets.size ());
  std::partial_sum (offsets.begin (), offsets.end (), offsets.begin ());
  const auto index
      = std::make_shared<Halide::Runtime::Buffer<int>> (int (entries));
  std::ranges::copy (offsets, index->data ());
  const auto table
      = std::make_shared<Halide::Runtime::Buffer<float>> (int (words));
  auto *dst = table->data ();
  for (const auto &s : stamps)
    {
      tiles (s, [&] (int tile)
               { (*index) (offsets[tile]++) = int (dst - table->data ()); });
      *dst++ = s.x;
      *dst++ = s.y;
      *dst++ = s.translation.real ();
      *dst++ = s.translation.imag ();
      *dst++ = s.radial;
      *dst++ = s.length ();
      for (int i = 0; i <= s.length (); ++i)
        *dst++ = s.weight (i);
    }
  auto map = chain.array<float> ({ 2, r.width, r.height });
  map->transpose (0, 1);
  map->transpose (1, 2);
  map->set_min (r.x, r.y, 0);
  chain.submit (kernels::liquify_map, table, index, side,
                warp_stamp::oversample, map);
  auto out = chain.allocate (r, input.format (), input.grid ());
  const auto filter = context.filters.warp;
  chain.submit (kernels::liquify, input, map, filter_width (filter),
                is_lanczos (filter), out);
  return out;
}
}
