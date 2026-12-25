/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/device.h"
#include "runtime/lattice.h"

namespace dt
{
template <int D> struct lattice_filter
{
  using indices = Halide::Runtime::Buffer<std::int32_t>;
  std::shared_ptr<indices> keys, vertices;
  std::shared_ptr<Halide::Runtime::Buffer<float>> weights;

  lattice_filter (device_chain &chain, pixel_rect r)
      : keys (chain.array<std::int32_t> ({ D + 1, r.width, r.height })),
        vertices (std::make_shared<indices> (D + 1, r.width, r.height)),
        weights (chain.array<float> ({ D + 1, r.width, r.height }))
  {
    keys->set_min (0, r.x, r.y);
    vertices->set_min (0, r.x, r.y);
    weights->set_min (0, r.x, r.y);
  }

  auto
  filter (device_chain &chain, const auto &source, const auto &splat,
          const auto &blur, std::size_t limit = SIZE_MAX) const
  {
    chain.read_host (keys);
    lattice<D> grid ({ keys->data (), keys->number_of_elements () },
                     vertices->data (), limit);
    auto values = chain.array<float> ({ D - 1, grid.size () });
    chain.submit (splat, source, vertices, weights, values);
    for (int axis = 0; axis <= D; ++axis)
      {
        auto edges = std::make_shared<indices> (2, grid.size ());
        grid.neighbors (axis, edges->data ());
        auto next = chain.array<float> ({ D - 1, grid.size () });
        chain.submit (blur, values, edges, next);
        values = std::move (next);
      }
    return values;
  }
};
}
