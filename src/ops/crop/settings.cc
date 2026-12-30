/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ir/operation_definition.hpp"
#include "ops/crop/tool.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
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

pixel_rect
crop_settings::sampled_area (const operation_frame &frame) const
{
  if (!frame.native)
    return area (frame.bounds);
  // rounding both edges of a reduced frame can remove a whole column
  const auto native = area (*frame.native);
  const auto scaled = grid_map (native, 1, { frame.scale }).bounds ();
  const auto left = std::round ((native.x - frame.native->x) * frame.scale);
  const auto top = std::round ((native.y - frame.native->y) * frame.scale);
  const auto width = std::min (scaled.width, frame.bounds.width);
  const auto height = std::min (scaled.height, frame.bounds.height);
  return { frame.bounds.x + std::min (int (left), frame.bounds.width - width),
           frame.bounds.y + std::min (int (top), frame.bounds.height - height),
           width, height };
}

void
crop_settings::set_area (pixel_rect input, pixel_rect r)
{
  left = float (double (r.x - input.x) / input.width);
  top = float (double (r.y - input.y) / input.height);
  right = float (double (r.x - input.x + r.width) / input.width);
  bottom = float (double (r.y - input.y + r.height) / input.height);
}

static bool
_valid (const crop_settings &p)
{
  return p.left < p.right && p.top < p.bottom;
}

static frame_change
_geometry (const crop_settings &p, const operation_frame &input)
{
  const auto area = p.sampled_area (input);
  return { .bounds = { 0, 0, area.width, area.height },
           .forward
           = [area] (point_in<space::input> q) -> point_in<space::output>
             { return { q.x - area.x, q.y - area.y }; },
           .reverse
           = [area] (point_in<space::output> q) -> point_in<space::input>
             { return { q.x + area.x, q.y + area.y }; } };
}

static input_area
_needs (const crop_settings &p, const operation_frame &input,
        output_area window)
{
  return source_area (_geometry (p, input), input.bounds, window);
}

using s = crop_settings;

static std::optional<initial_settings<s>>
_initial (const input_facts &facts)
{
  if (const auto &box = facts.user_crop)
    return initial_settings{ s{ box->left, box->top, box->right, box->bottom },
                             false };
  if (!facts.camera_aspect)
    return {};

  const auto frame = facts.sensor_geometry (facts.active).bounds;
  const auto ratio = facts.exif_orientation >= 5
                         ? facts.camera_aspect->turned ()
                         : *facts.camera_aspect;
  const float want = float (ratio.width) / ratio.height;
  const float have = float (frame.width) / frame.height;
  // some cameras already apply the chosen aspect (568e41788a iop/crop.c:937)
  if (std::min (want / have, have / want) > .995f)
    return {};

  s crop{ .aspect = crop_aspect::fixed, .ratio = ratio };
  crop.set_area (frame, fit_crop (frame, frame, ratio));
  return initial_settings{ crop };
}

extern const operation_spec crop_spec = operation_definition<s>{
  .label = "crop",
  .model = color_model::rgb,
  .fields
  = { { "left", &s::left, "left", 0, 1, .001, 4 },
      { "top", &s::top, "top", 0, 1, .001, 4 },
      { "right", &s::right, "right", 0, 1, .001, 4 },
      { "bottom", &s::bottom, "bottom", 0, 1, .001, 4 },
      { .key = "aspect",
        .value = &s::aspect,
        .label = "aspect",
        .choices = { "freehand", "original image", "original image, turned",
                     "fixed" } },
      { "aspect_width", [] (auto &p) -> auto & { return p.ratio.width; },
        "aspect width", 1, 1e9, 1, 0 },
      { "aspect_height", [] (auto &p) -> auto & { return p.ratio.height; },
        "aspect height", 1, 1e9, 1, 0 } },
  .needs = _needs,
  .geometry = _geometry,
  .valid = _valid,
  .order = 24.5,
  .initial = _initial,
  .instances = instance_policy::saved_multiple
};
}
