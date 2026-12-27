/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorcorrection/settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = colorcorrection_settings;
extern const operation_spec colorcorrection_spec = operation_definition<s>{
  .label = N_ ("color correction"),
  .model = color_model::lab,
  .fields = { { .key = "hia",
                .value = &s::hia,
                .label = N_ ("highlight a*"),
                .min = -s::chroma_limit,
                .max = s::chroma_limit,
                .hidden = true },
              { .key = "hib",
                .value = &s::hib,
                .label = N_ ("highlight b*"),
                .min = -s::chroma_limit,
                .max = s::chroma_limit,
                .hidden = true },
              { .key = "loa",
                .value = &s::loa,
                .label = N_ ("shadow a*"),
                .min = -s::chroma_limit,
                .max = s::chroma_limit,
                .hidden = true },
              { .key = "lob",
                .value = &s::lob,
                .label = N_ ("shadow b*"),
                .min = -s::chroma_limit,
                .max = s::chroma_limit,
                .hidden = true },
              { .key = "saturation",
                .value = &s::saturation,
                .label = N_ ("saturation"),
                .min = -3,
                .max = 3,
                .tooltip = N_ ("set the global saturation") } },
  .order = 55,
  .presets
  = { { N_ ("warm tone"), { .hib = 3 } },
      { N_ ("warming filter"), { .hia = -.95f, .hib = 4.5f, .loa = 3.55f } },
      { N_ ("cooling filter"), { .hia = .95f, .hib = -4.5f, .loa = -3.55f } } }
};
}
