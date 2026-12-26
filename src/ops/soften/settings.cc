/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/soften/settings.h"
#include "ir/operation_definition.hpp"
#include "ops/soften/filter.h"

namespace dt::ops
{
static input_area
_needs (const soften_settings &params, const operation_frame &frame,
        output_area window)
{
  return soften_blur (frame).needs (params.size, frame, window);
}

static operation_memory
_memory (const soften_settings &, const operation_frame &)
{
  return { 3 * box_filter::memory.bytes_per_pixel };
}

using s = soften_settings;
extern const operation_spec soften_spec
    = operation_definition<s>{ .label = N_ ("soften"),
                               .model = color_model::rgb,
                               .fields
                               = { { .key = "size",
                                     .value = &s::size,
                                     .label = N_ ("size"),
                                     .max = 100,
                                     .tooltip = N_ ("the size of blur"),
                                     .suffix = "%" },
                                   { .key = "saturation",
                                     .value = &s::saturation,
                                     .label = N_ ("saturation"),
                                     .max = 100,
                                     .tooltip = N_ ("the saturation of blur"),
                                     .suffix = "%" },
                                   { .key = "brightness",
                                     .value = &s::brightness,
                                     .label = N_ ("brightness"),
                                     .min = -2,
                                     .max = 2,
                                     .tooltip = N_ ("the brightness of blur"),
                                     .suffix = N_ (" EV") },
                                   { .key = "amount",
                                     .value = &s::amount,
                                     .label = N_ ("mix"),
                                     .max = 100,
                                     .tooltip = N_ ("the mix of effect"),
                                     .suffix = "%" } },
                               .needs = _needs,
                               .memory = _memory,
                               .order = 66 };
}
