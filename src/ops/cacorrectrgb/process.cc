/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/cacorrectrgb.h"
#include "kernels/cacorrectrgb_refined.h"
#include "ops/cacorrectrgb/sampling.h"
#include "runtime/gaussian.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
cacorrectrgb (device_chain &chain, const image_buffer &input,
              const cacorrectrgb_settings &p, const operation_context &context)
{
  if (input.bounds () != context.frame.bounds)
    throw std::invalid_argument (
        "chromatic aberrations requires the whole frame");

  const cacorrectrgb_sampling model (p, context.frame);
  const auto fine = gaussian_coefficients (model.sigma / model.downsize);
  const auto artifacts = gaussian_coefficients (model.sigma);
  const float safety = std::pow (20.f, 1.f - p.strength);
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  if (p.refine_manifolds)
    {
      const double coarse_sigma = std::max (
          p.radius * p.radius * std::min (context.frame.scale, 1.), 1.);
      const auto coarse
          = gaussian_coefficients (coarse_sigma / model.downsize);
      chain.submit (kernels::cacorrectrgb_refined, input,
                    int (p.guide_channel), int (p.mode), safety, model.width,
                    model.height, coarse[0], coarse[1], coarse[2], coarse[3],
                    coarse[4], coarse[5], coarse[6], coarse[7], fine[0],
                    fine[1], fine[2], fine[3], fine[4], fine[5], fine[6],
                    fine[7], artifacts[0], artifacts[1], artifacts[2],
                    artifacts[3], artifacts[4], artifacts[5], artifacts[6],
                    artifacts[7], output);
    }
  else
    chain.submit (kernels::cacorrectrgb, input, int (p.guide_channel),
                  int (p.mode), safety, model.width, model.height, fine[0],
                  fine[1], fine[2], fine[3], fine[4], fine[5], fine[6],
                  fine[7], artifacts[0], artifacts[1], artifacts[2],
                  artifacts[3], artifacts[4], artifacts[5], artifacts[6],
                  artifacts[7], output);
  return output;
}
}
