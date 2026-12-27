/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/camera.h"
#include "core/contract.hpp"
#include "runtime/camera_profile.h"
#include "runtime/matrix.h"
#include "runtime/operation.h"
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

static sensor_columns
_matrix (const operation_context &context)
{
  const auto &facts = *context.frame.facts;
  sensor_columns result{};
  if (!facts.xyz_to_camera)
    {
      std::ranges::copy (working_profile (context.working).to_xyz,
                         result.begin ());
      return result;
    }

  return camera_to_pcs (*facts.xyz_to_camera, facts.fourth);
}

sensor_columns
camera_to_pcs (const std::array<float, 9> &matrix,
               const std::optional<fourth_channel> &fourth)
{
  sensor_columns result{};
  // normalize the rows so an equal camera response maps to the white
  // (common/colorspaces.c:2609-2626), then adapt the primaries to the ICC PCS
  const auto white = _d65 ();
  const int colors = fourth ? 4 : 3;
  std::array<cmsVEC3, 4> camera{};
  for (int i = 0; i < colors; ++i)
    {
      const auto *row = i < 3 ? matrix.data () + 3 * i : fourth->xyz.data ();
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
  if (fourth)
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
camera_to_working (const operation_context &context)
{
  const auto camera = _matrix (context);
  sensor_columns result;
  const auto from_xyz = matrix_of (working_profile (context.working).from_xyz);
  for (int i = 0; i < 4; ++i)
    {
      const auto *xyz = camera.data () + 3 * i;
      std::ranges::copy (applied (from_xyz, { { xyz[0], xyz[1], xyz[2] } }).n,
                         &result[3 * i]);
    }
  return result;
}

std::optional<std::array<float, 3>>
light_of (double x, double y, double z)
{
  const auto sum = x + y + z;
  if (!(y > 0) || !usable_light (x / sum, y / sum))
    return {};
  return std::array{ float (x / y), 1.f, float (z / y) };
}

std::optional<std::array<float, 3>>
camera_illuminant (const operation_context &context)
{
  if (context.camera)
    return context.camera->illuminant;
  const auto camera = _matrix (context);
  const auto &facts = *context.frame.facts;
  const auto &gains = context.sensor_gains;
  const auto &n = present (facts.as_shot_neutral);
  const std::array neutral{ n[0], n[1], n[2],
                            facts.fourth ? facts.fourth->neutral : 0 };
  cmsVEC3 xyz{};
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 3; ++j)
      xyz.n[j] += camera[3 * i + j] * neutral[i] * gains[i];
  xyz = applied (adaptation (*cmsD50_XYZ (), _d65 ()), xyz);
  return light_of (xyz.n[0], xyz.n[1], xyz.n[2]);
}
}
