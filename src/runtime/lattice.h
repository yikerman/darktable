/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit_binding.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace dt
{
// a simplex extends at most one spatial sigma from its sample. traversing
// all axes in turn can move two more, followed by the output simplex
inline int
lattice_radius (float sigma)
{
  return int (std::ceil (4. * sigma));
}

template <int D> class lattice
{
  static constexpr int n = D + 1;
  using key = std::array<std::int32_t, D>;
  std::vector<key> nodes;
  std::vector<std::int32_t> slots;

  // the omitted coordinate is minus the sum of the other D coordinates
  static key
  next (key k, int axis, int direction)
  {
    for (int i = 0; i < D; ++i)
      k[i] += (i == axis ? -D : 1) * direction;
    return k;
  }

  std::size_t
  slot (const key &k) const
  {
    std::uint32_t hash = 0;
    for (const auto x : k)
      hash = (hash + std::uint32_t (x)) * 2531011u;
    auto i = (std::uint64_t (hash) * slots.size ()) >> 32;
    while (slots[i] >= 0 && nodes[slots[i]] != k)
      if (++i == slots.size ())
        i = 0;
    return i;
  }

  int
  intern (const key &k)
  {
    auto &id = slots[slot (k)];
    if (id < 0)
      {
        if (nodes.size () == slots.size () / 2)
          throw std::length_error ("lattice exceeds its support");
        id = int (nodes.size ());
        nodes.push_back (k);
      }
    return id;
  }

public:
  static operation_support
  support (operation_grid grid, float sigma, std::size_t limit = SIZE_MAX)
  {
    const int radius = lattice_radius (sigma);
    // the chain retains one table per pass and both copies on an accelerator
    constexpr auto index = sizeof (std::int32_t);
    constexpr auto neighbors = n * 2 * index;
    constexpr auto values = (n + 1) * (D - 1) * sizeof (float);
    constexpr auto host = sizeof (key) + 2 * index + neighbors;
    constexpr auto managed = 2 * values + neighbors;
    constexpr auto projection
        = 2 * (n * (index + sizeof (float)) + (D == 3 ? sizeof (float) : 0))
          + n * index;
    const auto minimum = std::size_t (std::min (grid.width, radius + 1))
                         * std::min (grid.height, radius + 1);
    if (limit < n * minimum)
      return { radius, n * index, limit * host,
               projection + (limit * managed + minimum - 1) / minimum };
    return { radius, n * (index + host), 0, projection + n * managed };
  }

  // projection supplies integer simplex descriptors. the host only assigns
  // sparse storage and edges, never reading weights or image samples
  lattice (std::span<const std::int32_t> descriptors, std::int32_t *indices,
           std::size_t limit)
      : slots (2 * std::min (descriptors.size (), limit), -1)
  {
    nodes.reserve (slots.size () / 2);
    while (!descriptors.empty ())
      {
        key k;
        std::copy_n (descriptors.begin (), D, k.begin ());
        auto order = descriptors[D];
        *indices++ = intern (k);
        for (int step = 1; step < n; ++step, order >>= 3)
          {
            k = next (k, order & 7, 1);
            *indices++ = intern (k);
          }
        descriptors = descriptors.subspan (n);
      }
  }

  int
  size () const
  {
    return int (nodes.size ());
  }

  void
  neighbors (int axis, std::int32_t *indices) const
  {
    for (const auto &k : nodes)
      {
        *indices++ = slots[slot (next (k, axis, 1))];
        *indices++ = slots[slot (next (k, axis, -1))];
      }
  }
};
}
