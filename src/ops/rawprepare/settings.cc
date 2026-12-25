/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/rawprepare/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
static frame_change
_geometry (const rawprepare_settings &, const operation_frame &frame)
{
  return { .bounds = tag<space::output> (frame.facts->active),
           .forward
           = [] (point_in<space::input> p) { return tag<space::output> (p); },
           .reverse = [] (point_in<space::output> p)
             { return tag<space::input> (p); } };
}

static input_area
_needs (const rawprepare_settings &, const operation_frame &,
        output_area window)
{
  return next (window);
}

static std::optional<rawprepare_settings>
_initial (const input_facts &facts)
{
  return facts.mosaic () ? std::optional{ rawprepare_settings{} }
                         : std::nullopt;
}

extern const operation_spec rawprepare_spec
    = operation_definition<rawprepare_settings>{ .label
                                                 = "raw black/white point",
                                                 .model = color_model::none,
                                                 .needs = _needs,
                                                 .geometry = _geometry,
                                                 .reads = picture::codes,
                                                 .gives = picture::mosaic,
                                                 .order = 1,
                                                 .initial = _initial };
}
