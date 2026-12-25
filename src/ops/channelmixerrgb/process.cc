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
  const auto xyz = p.illuminant == scene_illuminant::custom
                       ? std::array{ p.x / p.y, 1.f, (1 - p.x - p.y) / p.y }
                       : camera_illuminant (read_camera (*context.frame.facts),
                                            context.saturation);

  // CAT16 at full adaptation (common/chromatic_adaptation.h:92,313-329).
  // fold into one linear operation, preserving negative and HDR working
  // samples
  constexpr cmsMAT3 cat{ { { { .401288, .650173, -.051461 } },
                           { { -.250268, 1.204414, .045854 } },
                           { { -.002079, .048952, .953127 } } } };
  const auto white
      = applied (cat, { { cmsD50_XYZ ()->X, 1., cmsD50_XYZ ()->Z } });
  const auto origin
      = applied (cat, { { xyz[0] / xyz[1], 1., xyz[2] / xyz[1] } });
  const auto &profile = working_profile (context.working);
  auto adapted = product (cat, matrix_of (profile.to_xyz));
  for (int c = 0; c < 3; ++c)
    {
      if (!(origin.n[c] > 0))
        throw std::invalid_argument ("nonpositive cone response");
      for (double &value : adapted.v[c].n)
        value *= white.n[c] / origin.n[c];
    }
  return apply_matrix (input,
                       columns (product (matrix_of (profile.from_xyz),
                                         product (inverse (cat), adapted))),
                       &chain);
}
}
