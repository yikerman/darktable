/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/camera.h"
#include "codecs/input.h"
#include "core/contract.hpp"
#include "runtime/matrix.h"
#include "runtime/point.h"

#include <algorithm>

namespace dt
{
static cmsCIEXYZ
_d65 ()
{
  constexpr cmsCIExyY white{ DT_D65_X, DT_D65_Y, 1 };
  cmsCIEXYZ result;
  cmsxyY2XYZ (&result, &white);
  return result;
}

sensor_columns
camera_to_xyz (const input_facts &facts,
               dt_colorspaces_color_profile_type_t working)
{
  sensor_columns result{};
  if (const auto &[type, icc] = facts.assigned; type != DT_COLORSPACE_NONE)
    {
      std::ranges::copy (linear_primaries (icc ? *icc : linear_icc (type)),
                         result.begin ());
      return result;
    }
  if (!facts.xyz_to_camera)
    {
      std::ranges::copy (working_profile (working).to_xyz, result.begin ());
      return result;
    }

  // normalize the rows so an equal camera response maps to the white
  // (common/colorspaces.c:2609-2626), then adapt the primaries to the ICC PCS
  const auto white = _d65 ();
  const int colors = facts.fourth ? 4 : 3;
  std::array<cmsVEC3, 4> camera{};
  for (int i = 0; i < colors; ++i)
    {
      const auto *row = i < 3 ? facts.xyz_to_camera->data () + 3 * i
                              : facts.fourth->xyz.data ();
      const double response
          = row[0] * white.X + row[1] * white.Y + row[2] * white.Z;
      if (!(response > 0))
        throw std::invalid_argument ("invalid camera matrix");
      for (int j = 0; j < 3; ++j)
        camera[i].n[j] = row[j] / response;
    }
  // four colors overdetermine XYZ. solve the normal equations as in
  // dt_colorspaces_pseudoinverse (common/colorspaces.c:2495-2530)
  cmsMAT3 system{ { camera[0], camera[1], camera[2] } };
  std::array<cmsVEC3, 4> sites{
    { { { 1, 0, 0 } }, { { 0, 1, 0 } }, { { 0, 0, 1 } } }
  };
  if (facts.fourth)
    {
      sites = camera;
      system = {};
      for (const auto &row : camera)
        for (int i = 0; i < 3; ++i)
          for (int j = 0; j < 3; ++j)
            system.v[i].n[j] += row.n[i] * row.n[j];
    }
  const auto to_pcs
      = product (adaptation (white, *cmsD50_XYZ ()), inverse (system));
  for (int i = 0; i < colors; ++i)
    std::ranges::copy (applied (to_pcs, sites[i]).n, &result[3 * i]);
  return result;
}

sensor_columns
camera_to_working (const input_facts &facts,
                   dt_colorspaces_color_profile_type_t working)
{
  const auto camera = camera_to_xyz (facts, working);
  sensor_columns result;
  const auto from_xyz = matrix_of (working_profile (working).from_xyz);
  for (int i = 0; i < 4; ++i)
    {
      const auto *xyz = camera.data () + 3 * i;
      std::ranges::copy (applied (from_xyz, { { xyz[0], xyz[1], xyz[2] } }).n,
                         &result[3 * i]);
    }
  return result;
}

std::optional<std::array<float, 3>>
camera_illuminant (const input_facts &facts, const sensor_levels &gains,
                   dt_colorspaces_color_profile_type_t working)
{
  const auto camera = camera_to_xyz (facts, working);
  const auto &n = present (facts.as_shot_neutral);
  const std::array neutral{ n[0], n[1], n[2],
                            facts.fourth ? facts.fourth->neutral : 0 };
  cmsVEC3 xyz{};
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 3; ++j)
      xyz.n[j] += camera[3 * i + j] * neutral[i] * gains[i];
  xyz = applied (adaptation (*cmsD50_XYZ (), _d65 ()), xyz);
  const auto sum = xyz.n[0] + xyz.n[1] + xyz.n[2];
  if (!(xyz.n[1] > 0) || !usable_light (xyz.n[0] / sum, xyz.n[1] / sum))
    return {};
  return std::array{ float (xyz.n[0] / xyz.n[1]), 1.f,
                     float (xyz.n[2] / xyz.n[1]) };
}
}
