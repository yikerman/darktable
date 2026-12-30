/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/flip/settings.h"
#include "core/decoded_image.h"
#include "ir/operation_definition.hpp"
#include "ops/crop/settings.h"

namespace dt::ops
{
namespace
{
using enum orientation;
constexpr std::array from_exif{ upright,   horizontal, half,       vertical,
                                transpose, right,      transverse, left };

orientation
_in_axes (orientation first, orientation next)
{
  const unsigned n = unsigned (next);
  return unsigned (first) & 4
             ? orientation ((n & 4) | ((n & 1) << 1) | ((n & 2) >> 1))
             : next;
}

orientation
_compose (orientation first, orientation next)
{
  return orientation (unsigned (first) ^ unsigned (_in_axes (first, next)));
}
}

orientation
flip_settings::reset_step (int exif) const
{
  return value == automatic
             ? upright
             : _compose (_in_axes (value, value), from_exif.at (exif - 1));
}

flip_settings
flip_settings::then (orientation change, int exif) const
{
  return { _compose (value == automatic ? from_exif.at (exif - 1) : value,
                     change) };
}

grid_map
flip_settings::mapping (const operation_frame &frame) const
{
  // decoding or demosaicing has already applied the EXIF orientation.
  // only the difference to the requested absolute orientation remains
  if (value == automatic)
    return { frame.bounds, 1 };
  const auto camera = from_exif.at (frame.facts->exif_orientation - 1);
  const auto relative = _compose (_in_axes (camera, camera), value);
  const int exif
      = 1 + (std::ranges::find (from_exif, relative) - from_exif.begin ());
  return { frame.bounds, exif };
}

void
orient_crop (crop_settings &crop, orientation step)
{
  const auto reverse = [] (float &first, float &last)
    {
      const auto lo = 1.f - last;
      last = 1.f - first;
      first = lo;
    };
  if (unsigned (step) & 1)
    reverse (crop.left, crop.right);
  if (unsigned (step) & 2)
    reverse (crop.top, crop.bottom);
  if (unsigned (step) & 4)
    {
      std::swap (crop.left, crop.top);
      std::swap (crop.right, crop.bottom);
      if (crop.aspect == crop_aspect::fixed)
        crop.ratio = crop.ratio.turned ();
    }
}

using s = flip_settings;
extern const operation_spec flip_spec = operation_definition<s>{
  .label = N_ ("orientation"),
  .model = color_model::rgb,
  .fields
  = { { .key = "orientation",
        .value = &s::value,
        .label = N_ ("transform"),
        .choices
        = { N_ ("no rotation"), N_ ("flip horizontally"),
            N_ ("flip vertically"), N_ ("rotate by 180 degrees"),
            N_ ("transpose"), N_ ("rotate by  90 degrees"),
            N_ ("rotate by -90 degrees"), N_ ("transverse"), N_ ("auto") } } },
  .needs = [] (const s &p, const operation_frame &f, output_area w)
    { return tag<space::input> (p.mapping (f).required (w).value ()); },
  .geometry = [] (const s &p, const operation_frame &f) -> frame_change
    { return p.mapping (f); },
  .order = 16,
  .presets = { { N_ ("auto"), {} },
               { N_ ("no rotation"), { upright } },
               { N_ ("flip horizontally"), { horizontal } },
               { N_ ("flip vertically"), { vertical } },
               { N_ ("rotate by -90 degrees"), { right } },
               { N_ ("rotate by  90 degrees"), { left } },
               { N_ ("rotate by 180 degrees"), { half } } },
  .instances = instance_policy::single,
  .unsafe_copy = true,
  .preserve_on_overwrite = true
};
}
