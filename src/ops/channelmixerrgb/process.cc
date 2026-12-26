/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/channelmixerrgb/settings.h"
#include "runtime/camera.h"
#include "runtime/matrix.h"
#include "runtime/operation.h"
#include "runtime/point.h"

#include <bit>

namespace dt::ops
{
image_buffer
channelmixerrgb (device_chain &chain, const image_buffer &input,
                 const channelmixerrgb_settings &p,
                 const operation_context &context)
{
  const auto &facts = *context.frame.facts;
  const bool recorded = p.illuminant == scene_illuminant::as_shot;
  if (recorded && !facts.traits ().color_sensor ())
    return input;

  // CAT16 at full adaptation (common/chromatic_adaptation.h:313-329). fold
  // into one linear operation, preserving negative and HDR working samples
  constexpr auto cat = std::bit_cast<cmsMAT3> (cat16);
  cmsVEC3 light{ { p.x / p.y, 1, (1 - p.x - p.y) / p.y } };
  if (recorded)
    {
      const auto xyz = camera_illuminant (context);
      if (!xyz)
        return input;
      light = { { (*xyz)[0], (*xyz)[1], (*xyz)[2] } };
    }
  const cmsVEC3 white{ { d65_xyz[0], d65_xyz[1], d65_xyz[2] } };
  // the profiles have D50 as their white
  const auto from_pcs = adaptation (
      *cmsD50_XYZ (), cmsCIEXYZ{ white.n[0], white.n[1], white.n[2] });
  const auto &profile = working_profile (context.working);
  const auto adapted = product (adaptation (cat, light, white), from_pcs);
  return apply_matrix (
      chain, input,
      columns (product (matrix_of (profile.from_xyz),
                        product (product (inverse (from_pcs), adapted),
                                 matrix_of (profile.to_xyz)))));
}
}
