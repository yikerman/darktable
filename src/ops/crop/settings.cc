/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"

#include <algorithm>
#include <cmath>

namespace dt
{
crop_settings
crop_settings::from (const operation_values &v)
{
  return { v.get ("left"),
           v.get ("top"),
           v.get ("right"),
           v.get ("bottom"),
           crop_aspect (v.get<std::int32_t> ("aspect")),
           { v.get<std::int32_t> ("aspect_width"),
             v.get<std::int32_t> ("aspect_height") } };
}

operation_values
crop_settings::values () const
{
  return { "crop",
           { { "left", left },
             { "top", top },
             { "right", right },
             { "bottom", bottom },
             { "aspect", std::int32_t (aspect) },
             { "aspect_width", ratio.width },
             { "aspect_height", ratio.height } } };
}

pixel_rect
crop_settings::area (pixel_rect input) const
{
  const auto edge = [] (float f, int extent)
    { return int (std::round (double (f) * extent)); };
  const int x = std::min (edge (left, input.width), input.width - 1);
  const int y = std::min (edge (top, input.height), input.height - 1);
  return { input.x + x, input.y + y,
           std::max (edge (right, input.width) - x, 1),
           std::max (edge (bottom, input.height) - y, 1) };
}

void
crop_settings::set_area (pixel_rect input, pixel_rect r)
{
  left = float (double (r.x - input.x) / input.width);
  top = float (double (r.y - input.y) / input.height);
  right = float (double (r.x - input.x + r.width) / input.width);
  bottom = float (double (r.y - input.y + r.height) / input.height);
}

namespace ops
{
static bool
_valid (const operation_values &v)
{
  return v.get ("left") < v.get ("right") && v.get ("top") < v.get ("bottom");
}

static frame_change
_geometry (const operation_values &v, const operation_frame &input)
{
  const auto area = crop_settings::from (v).area (input.bounds);
  return { .bounds = { 0, 0, area.width, area.height },
           .forward
           = [area] (point_in<space::input> p) -> point_in<space::output>
             { return { p.x - area.x, p.y - area.y }; },
           .reverse
           = [area] (point_in<space::output> p) -> point_in<space::input>
             { return { p.x + area.x, p.y + area.y }; } };
}

static input_area
_needs (const operation_values &v, const operation_frame &input,
        output_area window)
{
  return source_area (_geometry (v, input), input.bounds, window);
}

extern const operation_spec crop_spec{
  .name = "crop",
  .label = "crop",
  .model = color_model::rgb,
  .fields = { { "left", "left", 0.f, 0, 1, .001, 4 },
              { "top", "top", 0.f, 0, 1, .001, 4 },
              { "right", "right", 1.f, 0, 1, .001, 4 },
              { "bottom", "bottom", 1.f, 0, 1, .001, 4 },
              { .key = "aspect",
                .label = "aspect",
                .initial = 0,
                .max = 3,
                .choices = { "freehand", "original image",
                             "original image, turned", "fixed" } },
              { "aspect_width", "aspect width", 1, 1, 1e9, 1, 0 },
              { "aspect_height", "aspect height", 1, 1, 1e9, 1, 0 } },
  .needs = _needs,
  .geometry = _geometry,
  .valid = _valid
};
}
}
