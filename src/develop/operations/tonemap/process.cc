/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "develop/render/lattice_filter.h"
#include "develop/render/operation.h"
#include "kernels/tonemap_blur.h"
#include "kernels/tonemap_project.h"
#include "kernels/tonemap_slice.h"
#include "kernels/tonemap_splat.h"

namespace dt::ops
{
image_buffer tonemap(device_chain &chain, const image_buffer &input, const operation_context &context)
{
  const auto r = input.bounds(), frame = context.domain;
  const float sigma = tone_sigma(context.params.get("extent"), frame.width, frame.height);
  // projection uses double intermediates for signed RGB and stable simplex ties
  chain.read_host(input);
  lattice_filter<3> lattice(chain, r);
  auto log_luma = chain.array<float>({r.width, r.height, 1});
  log_luma->set_min(r.x, r.y, 0);
  chain.submit<3>(kernels::tonemap_project, input, frame.x, frame.y, 1.f / sigma,
                  log_luma, lattice.keys, lattice.weights);
  auto values = lattice.filter(chain, log_luma, kernels::tonemap_splat, kernels::tonemap_blur,
                               tone_vertices(sigma, r.width, r.height));
  auto output = chain.allocate(r, input.format(), input.grid());
  chain.submit(kernels::tonemap_slice, values, lattice.vertices, lattice.weights, log_luma, input,
               1.f / context.params.get("contrast"), output);
  return output;
}
}
