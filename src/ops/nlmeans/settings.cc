/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/nlmeans/settings.h"
#include "ir/operation_definition.hpp"
#include "ops/nlmeans/search.h"

namespace dt::ops
{
static input_area
_needs (const nlmeans_settings &params, const operation_frame &frame,
        output_area window)
{
  const nlmeans_search search (params.radius, frame.scale);
  return search.reach ? around (window, search.patch + search.reach, frame)
                      : next (window);
}

static operation_memory
_memory (const nlmeans_settings &params, const operation_frame &frame)
{
  const nlmeans_search search (params.radius, frame.scale);
  if (!search.reach)
    return {};
  // one 64 by 32 working block per active strip, with each intermediate
  // expanded by the offsets of its consumers (see kernels/nlmeans.cc)
  const std::size_t dx = 2 * search.reach, dy = search.reach;
  const std::size_t diameter = 2 * search.patch;
  const auto scratch = [=] (std::size_t width)
    {
      return sizeof (float)
             * (4 * width * 32 + (width + dx) * (32 + dy)
                + (width + dx + diameter) * (2 * (32 + dy) + diameter));
    };
  // ceil(height / 32) <= height / 32 + 1, and scratch is affine in width
  return { (scratch (1) + 31) / 32, scratch (64) };
}

using s = nlmeans_settings;
extern const operation_spec nlmeans_spec = operation_definition<s>{
  .label = N_ ("astrophoto denoise"),
  .model = color_model::lab,
  .fields = { { .key = "radius",
                .value = &s::radius,
                .label = N_ ("patch size"),
                .max = 10,
                .digits = 0,
                .tooltip = N_ ("radius of the patches to match"),
                .soft_max = 4 },
              { .key = "strength",
                .value = &s::strength,
                .label = N_ ("strength"),
                .max = 100000,
                .digits = 0,
                .tooltip = N_ ("strength of the effect"),
                .soft_max = 100,
                .suffix = "%" },
              { .key = "luma",
                .value = &s::luma,
                .label = N_ ("luma"),
                .digits = 0,
                .display_scale = 100,
                .tooltip = N_ ("how much to smooth brightness"),
                .suffix = "%" },
              { .key = "chroma",
                .value = &s::chroma,
                .label = N_ ("chroma"),
                .digits = 0,
                .display_scale = 100,
                .tooltip = N_ ("how much to smooth colors"),
                .suffix = "%" } },
  .needs = _needs,
  .memory = _memory,
  .order = 29
};
}
