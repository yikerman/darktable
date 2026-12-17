/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "halide/kernels.h"
#include "iop/Permutohedral.h"

#include <HalideBuffer.h>
#include <memory>

namespace dt
{
// the input and output simplices extend by at most one spatial sigma each.
// one step along each lattice axis adds at most two sigma in total
inline int lattice_support(const float sigma)
{
  return (int)ceilf(4.f * sigma);
}

template<int D>
class Lattice
{
  using Table = HashTablePermutohedral<D, D - 1>;
  using Key = typename Table::Key;
  static constexpr int n = D + 1;
  const size_t pixels;
  const std::unique_ptr<int32_t[]> indices;
  const std::unique_ptr<float[]> barycentric;
  Table table;

public:
  Halide::Runtime::Buffer<int32_t> vertices;
  Halide::Runtime::Buffer<float> weights, values;

  explicit Lattice(const dt_iop_roi_t *in)
    : pixels((size_t)in->width * in->height),
      indices(std::make_unique<int32_t[]>(n * pixels)),
      barycentric(std::make_unique<float[]>(n * pixels)),
      vertices(indices.get(), n, in->width, in->height),
      weights(barycentric.get(), n, in->width, in->height)
  {
    vertices.set_min(0, in->x, in->y);
    weights.set_min(0, in->x, in->y);
  }

  template<typename Splat, typename Blur>
  int filter(halide_buffer_t *input, Splat splat, Blur blur, const size_t estimate = 0)
  {
    using Halide::Runtime::Buffer;
    table.setSize(estimate);
    for(size_t i = 0; i < pixels; ++i)
    {
      // replace the first vertex and packed axis numbers with the
      // indices of the vertices reached by walking the simplex
      int32_t *const row = indices.get() + n * i;
      Key key;
      for(int j = 0; j < D; ++j) key.setKey(j, row[j]);
      key.setHash();
      int order = row[D];
      // reserve before probing. lookupOffset() otherwise inserts the first
      // key after growth in a slot computed with the old mask (Permutohedral.h:280)
      if(table.size() + n > table.maxFill()) table.grow();
      row[0] = table.lookupOffset(key);
      for(int k = 1; k < n; ++k, order >>= 3)
      {
        key = Key(key, order & 7, 1);
        row[k] = table.lookupOffset(key);
      }
    }

    static_assert(sizeof(typename Table::Value) == (D - 1) * sizeof(float));
    const int count = table.size();
    const auto scratch = std::make_unique<float[]>((D - 1) * table.size());
    const auto adjacent = std::make_unique<int32_t[]>(2 * table.size());
    values = Buffer<float>(table.getValues()[0].value, D - 1, count);
    Buffer<float> next(scratch.get(), D - 1, count);
    Buffer<int32_t> neighbors(adjacent.get(), 2, count);
    int err = splat(input, vertices, weights, values);
    if(err) return err;
    static_assert(n % 2 == 0, "the final pass must return the result to table storage");
    for(int axis = 0; axis < n; ++axis)
    {
      DT_OMP_FOR(shared(adjacent, table))
      for(int v = 0; v < count; ++v)
      {
        const auto &key = table.getKeys()[v];
        adjacent[2 * v] = table.lookupOffset(Key(key, axis, 1), false);
        adjacent[2 * v + 1] = table.lookupOffset(Key(key, axis, -1), false);
      }
      err = blur(values, neighbors, next);
      if(err) return err;
      std::swap(values, next);
    }
    return 0;
  }
};
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
