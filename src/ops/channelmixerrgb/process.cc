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

  // CAT16 at full adaptation (common/chromatic_adaptation.h:92,313-329).
  // fold into one linear operation, preserving negative and HDR working
  // samples
  constexpr cmsMAT3 cat{ { { { .401288, .650173, -.051461 } },
                           { { -.250268, 1.204414, .045854 } },
                           { { -.002079, .048952, .953127 } } } };
  constexpr cmsCIExyY d65{ DT_D65_X, DT_D65_Y, 1 };
  cmsCIEXYZ white;
  cmsxyY2XYZ (&white, &d65);
  // the profiles have D50 as their white
  const auto from_pcs = adaptation (*cmsD50_XYZ (), white);
  cmsVEC3 light{ { p.x / p.y, 1, (1 - p.x - p.y) / p.y } };
  if (recorded)
    {
      const auto xyz
          = camera_illuminant (facts, context.saturation, context.working);
      light = { { xyz[0], xyz[1], xyz[2] } };
    }
  const auto wanted = applied (cat, { { white.X, white.Y, white.Z } });
  const auto origin = applied (cat, light);
  const auto &profile = working_profile (context.working);
  const auto cones = product (cat, from_pcs);
  auto adapted = product (cones, matrix_of (profile.to_xyz));
  for (int c = 0; c < 3; ++c)
    {
      if (!(origin.n[c] > 0))
        throw std::invalid_argument ("nonpositive cone response");
      for (double &value : adapted.v[c].n)
        value *= wanted.n[c] / origin.n[c];
    }
  return apply_matrix (chain, input,
                       columns (product (matrix_of (profile.from_xyz),
                                         product (inverse (cones), adapted))));
}
}
