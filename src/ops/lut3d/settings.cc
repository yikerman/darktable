/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "settings.h"
#include "ir/operation_definition.hpp"

namespace dt::ops
{
using s = lut3d_settings;
extern const operation_spec lut3d_spec = operation_definition<s>{
  .label = N_ ("LUT 3D"),
  .model = color_model::rgb,
  .fields
  = { { .key = "colorspace",
        .value = &s::colorspace,
        .label = N_ ("application color space"),
        .choices = { N_ ("sRGB"), N_ ("Adobe RGB"), N_ ("gamma Rec709 RGB"),
                     N_ ("linear Rec709 RGB"), N_ ("linear Rec2020 RGB"),
                     N_ ("linear ProPhoto RGB") },
        .tooltip
        = N_ ("select the color space in which the LUT has to be applied") },
      { .key = "interpolation",
        .value = &s::interpolation,
        .label = N_ ("interpolation"),
        .choices = { N_ ("tetrahedral"), N_ ("trilinear"), N_ ("pyramid") },
        .tooltip = N_ ("select the interpolation method") },
      { .key = "cube",
        .value = &s::cube,
        .label = N_ ("LUT data"),
        .hidden = true },
      { .key = "level",
        .value = &s::level,
        .label = N_ ("LUT size"),
        .max = 256,
        .hidden = true },
      { .key = "lutname",
        .value = &s::lutname,
        .label = N_ ("LUT name"),
        .hidden = true },
      { .key = "filepath",
        .value = &s::filepath,
        .label = N_ ("LUT file"),
        .hidden = true } },
  .memory =
      [] (const s &p, const operation_frame &)
    {
      return operation_memory{ .fixed_bytes = 3 * sizeof (float) * p.level
                                              * p.level * p.level };
    },
  .valid =
      [] (const s &p)
    {
      if (!p.cube)
        return p.level == 0 && p.filepath.empty () && p.lutname.empty ();
      const std::filesystem::path path (p.filepath);
      return p.level >= 2 && !path.has_root_path ()
             && !p.filepath.contains ('\\')
             && !std::ranges::contains (path, "..");
    },
  // the v5 stack places lut3d between spektrafilm and colisa despite
  // the old numeric key (common/iop_order.c:391-393,641-643)
  .order = 46.8
};
}
