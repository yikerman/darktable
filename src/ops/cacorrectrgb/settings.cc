/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/operation_definition.hpp"
#include "ops/cacorrectrgb/sampling.h"

namespace dt::ops
{
static input_area
_needs (const cacorrectrgb_settings &, const operation_frame &frame,
        output_area)
{
  // both ends of the Gaussian scan lines contribute to each sample
  return frame.bounds;
}

static operation_memory
_memory (const cacorrectrgb_settings &p, const operation_frame &frame)
{
  const cacorrectrgb_sampling model (p, frame);
  // pairs, one intermediate blur and two opposing four-channel scans
  constexpr std::size_t scan_planes = 2 * 4;
  constexpr std::size_t artifact_planes = 4 + 4 + scan_planes;
  // reduced source, mean, samples, both manifolds, refinement priors
  // and the separable blur of the weighted samples
  const std::size_t model_planes
      = 3 + 3 + 5 + 6 + (p.refine_manifolds ? 6 : 0) + 4 + scan_planes;
  const std::size_t seeds
      = 2 * scan_planes
        * std::size_t (std::max (frame.bounds.width, frame.bounds.height));
  return { .bytes_per_pixel = artifact_planes * sizeof (float),
           .fixed_bytes = (model_planes * std::size_t (model.width)
                               * std::size_t (model.height)
                           + seeds)
                          * sizeof (float) };
}

using s = cacorrectrgb_settings;
extern const operation_spec cacorrectrgb_spec = operation_definition<s>{
  .label = N_ ("chromatic aberrations"),
  .model = color_model::rgb,
  .fields = { { .key = "guide_channel",
                .value = &s::guide_channel,
                .label = N_ ("guide"),
                .choices = { N_ ("red"), N_ ("green"), N_ ("blue") },
                .tooltip = N_ ("channel used as a reference to\n"
                               "correct the other channels.\n"
                               "use sharpest channel if some\n"
                               "channels are blurry.\n"
                               "try changing guide channel if you\n"
                               "have artifacts.") },
              { .key = "radius",
                .value = &s::radius,
                .label = N_ ("radius"),
                .min = 1,
                .max = 500,
                .tooltip = N_ ("increase for stronger correction"),
                .soft_max = 20 },
              { .key = "strength",
                .value = &s::strength,
                .label = N_ ("strength"),
                .max = 4,
                .tooltip = N_ ("balance between smoothing colors\n"
                               "and preserving them.\n"
                               "high values can lead to overshooting\n"
                               "and edge bleeding.") },
              { .key = "mode",
                .value = &s::mode,
                .label = N_ ("correction mode"),
                .choices = { N_ ("standard"), N_ ("darken only"),
                             N_ ("brighten only") },
                .tooltip = N_ ("correction mode to use.\n"
                               "can help with multiple\n"
                               "instances for very damaged\n"
                               "images.\n"
                               "darken only is particularly\n"
                               "efficient to correct blue\n"
                               "chromatic aberration.") },
              { .key = "refine_manifolds",
                .value = &s::refine_manifolds,
                .label = N_ ("very large chromatic aberration"),
                .tooltip = N_ ("runs an iterative approach\n"
                               "with several radii.\n"
                               "improves result on images\n"
                               "with very large chromatic\n"
                               "aberrations, but can smooth\n"
                               "colors too much on other\n"
                               "images.") } },
  .needs = _needs,
  .memory = _memory,
  .order = 13.5
};
}
