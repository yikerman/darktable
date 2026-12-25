/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/bloom/settings.h"
#include "ir/operation_definition.hpp"
#include "runtime/box.h"

namespace dt::ops
{
static input_area
_needs (const bloom_settings &params, const operation_frame &frame,
        output_area window)
{
  return bloom_blur.needs (params.size, frame, window);
}

static operation_memory
_memory (const bloom_settings &, const operation_frame &)
{
  return bloom_blur.memory;
}

using s = bloom_settings;
extern const operation_spec bloom_spec
    = operation_definition<s>{ .label = "bloom",
                               .model = color_model::lab,
                               .fields
                               = { { .key = "size",
                                     .value = &s::size,
                                     .label = "size (%)",
                                     .max = 100,
                                     .step = 1,
                                     .tooltip = "the size of bloom" },
                                   { .key = "threshold",
                                     .value = &s::threshold,
                                     .label = "threshold (%)",
                                     .max = 100,
                                     .step = 1,
                                     .tooltip = "the threshold of light" },
                                   { .key = "strength",
                                     .value = &s::strength,
                                     .label = "strength (%)",
                                     .max = 100,
                                     .step = 1,
                                     .tooltip = "the strength of bloom" } },
                               .needs = _needs,
                               .memory = _memory,
                               .order = 61 };
}
