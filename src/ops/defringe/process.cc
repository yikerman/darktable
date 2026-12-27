/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/defringe.h"
#include "runtime/gaussian.h"
#include "runtime/operation.h"
#include "settings.h"

namespace dt::ops
{
static void
_lattice (int *offsets, int count, int successor, int span)
{
  for (int i = 0; i < count; ++i)
    {
      const float x = float (i) / float (count);
      const float y = float (i) * (float (successor) / float (count));
      offsets[2 * i] = int (std::round (x * span - .5f * span));
      offsets[2 * i + 1]
          = int (std::round ((y - std::floor (y)) * span - .5f * span));
    }
}

image_buffer
defringe (device_chain &chain, const image_buffer &input,
          const defringe_settings &p, const operation_context &context)
{
  const auto area = input.bounds ();
  pre (area == pixel_rect (context.frame.bounds));
  const float sigma = float (p.radius * context.frame.scale);
  const float reach = 2 * std::ceil (sigma);
  if (std::min (area.width, area.height) <= 2 * reach)
    return input;

  const int radius = int (reach);
  constexpr std::array fibonacci{ 8, 13, 21, 34, 55, 89, 144, 233 };
  const auto next
      = std::lower_bound (fibonacci.begin () + 1, fibonacci.end () - 2,
                          std::int64_t (radius) * radius);
  const int neighbors = next[-1], samples = *next;
  auto table = std::make_shared<Halide::Runtime::Buffer<int>> (
      2 * (neighbors + samples));
  _lattice (table->data (), neighbors, samples, std::max (radius, 3));
  _lattice (table->data () + 2 * neighbors, samples, next[1], 24 + 4 * radius);

  const auto k = gaussian_coefficients (sigma, 1);
  auto output = chain.allocate (area, input.format (), input.grid ());
  chain.submit (kernels::defringe, input, table, neighbors, int (p.op_mode),
                p.thresh, k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7],
                output);
  return output;
}
}
