/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/bilateral_direct.h"
#include "kernels/copy_window.h"
#include "kernels/permutohedral_blur.h"
#include "kernels/permutohedral_project.h"
#include "kernels/permutohedral_slice.h"
#include "kernels/permutohedral_splat.h"
#include "runtime/lattice_filter.h"
#include "runtime/operation.h"
#include "settings.h"

namespace dt::ops
{
image_buffer
bilateral (device_chain &chain, const image_buffer &input,
           const operation_context &context)
{
  const auto &params = context.params;
  const auto domain = context.domain;
  const bilateral_filter filter (
      params.get ("radius"),
      { domain.width, domain.height, input.grid ().scale });
  const float red = params.get ("red"), green = params.get ("green"),
              blue = params.get ("blue");
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  if (!filter.radius)
    chain.submit (kernels::copy_window, input, 0, 0, output);
  else if (filter.direct ())
    chain.submit (kernels::bilateral_direct, input, filter.radius,
                  filter.sigma, red, green, blue, output);
  else
    {
      chain.read_host (input);
      lattice_filter<5> lattice (chain, input.bounds ());
      chain.submit<2> (kernels::permutohedral_project, input,
                       1.f / filter.sigma, 1.f / red, 1.f / green, 1.f / blue,
                       lattice.keys, lattice.weights);
      const auto values
          = lattice.filter (chain, input, kernels::permutohedral_splat,
                            kernels::permutohedral_blur);
      chain.submit (kernels::permutohedral_slice, values, lattice.vertices,
                    lattice.weights, input, output);
    }
  return output;
}
}
