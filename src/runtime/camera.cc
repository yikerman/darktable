/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/camera.h"
#include "runtime/matrix.h"
#include "runtime/point.h"

namespace dt
{
camera_profile
read_camera (const input_facts &facts)
{
  if (facts.kind () == input_kind::monochrome)
    return {};
  if (!facts.xyz_to_camera)
    throw std::invalid_argument ("missing camera matrix");
  cmsCIEXYZ white;
  if (facts.calibration_illuminant == 21)
    {
      constexpr cmsCIExyY d65{ .31271, .32902, 1. };
      cmsxyY2XYZ (&white, &d65);
    }
  else if (facts.calibration_illuminant == 23)
    white = *cmsD50_XYZ ();
  else
    throw std::invalid_argument ("unsupported camera reference illuminant");

  // normalize the DNG rows so an equal camera response maps to reference white
  // (common/colorspaces.c:2609-2626), then adapt the primaries to the ICC PCS
  const int colors = facts.fourth ? 4 : 3;
  std::array<cmsVEC3, 4> camera{};
  for (int i = 0; i < colors; ++i)
    {
      const auto *row = i < 3 ? facts.xyz_to_camera->data () + 3 * i
                              : facts.fourth->xyz.data ();
      const double response
          = row[0] * white.X + row[1] * white.Y + row[2] * white.Z;
      if (!(response > 0))
        throw std::invalid_argument ("invalid camera white response");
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
  const auto solved = inverse (system);
  camera_profile result;
  if (const auto &n = facts.as_shot_neutral)
    result.as_shot_neutral = { (*n)[0], (*n)[1], (*n)[2],
                               facts.fourth ? facts.fourth->neutral : 0 };
  for (int i = 0; i < colors; ++i)
    {
      const auto column = applied (solved, sites[i]);
      const cmsCIEXYZ primary{ column.n[0], column.n[1], column.n[2] };
      cmsCIEXYZ adapted;
      if (!cmsAdaptToIlluminant (&adapted, &white, cmsD50_XYZ (), &primary))
        throw std::invalid_argument ("invalid camera primaries");
      result.to_xyz[3 * i] = adapted.X;
      result.to_xyz[3 * i + 1] = adapted.Y;
      result.to_xyz[3 * i + 2] = adapted.Z;
    }
  return result;
}

sensor_columns
camera_to_working (const input_facts &facts,
                   dt_colorspaces_color_profile_type_t working)
{
  const auto camera = read_camera (facts);
  sensor_columns result;
  const auto from_xyz = matrix_of (working_profile (working).from_xyz);
  for (int i = 0; i < 4; ++i)
    {
      const auto *xyz = camera.to_xyz.data () + 3 * i;
      const auto rgb = applied (from_xyz, { { xyz[0], xyz[1], xyz[2] } });
      for (int j = 0; j < 3; ++j)
        result[3 * i + j] = rgb.n[j];
    }
  return result;
}

std::array<float, 3>
camera_illuminant (const camera_profile &camera, const sensor_levels &gains)
{
  if (!camera.as_shot_neutral)
    throw std::invalid_argument ("missing as-shot neutral");
  const auto &neutral = *camera.as_shot_neutral;
  cmsVEC3 xyz{};
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 3; ++j)
      xyz.n[j] += camera.to_xyz[3 * i + j] * neutral[i] * gains[i];
  if (!(xyz.n[1] > 0))
    throw std::invalid_argument ("invalid scene white");
  return { float (xyz.n[0] / xyz.n[1]), 1.f, float (xyz.n[2] / xyz.n[1]) };
}
}
