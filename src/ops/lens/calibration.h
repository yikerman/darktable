/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "ops/lens/settings.h"

namespace dt::ops
{
struct radial_profile
{
  std::vector<float> radii, factors, vig_radii, vignette;
  float scale;
  pixel_point center;
  float inv_radius;
  int applied = 0;
  pixel_point map (pixel_point q, int channel) const;
};

struct lens_calibration
{
  lens_settings settings;
  grid_map sensor;
  pixel_point center;
  float inv_radius;
  std::optional<radial_profile> embedded{};
  struct modifier;
  std::shared_ptr<const modifier> profile{};
  int applied = 0;
  bool warp = false;

  lens_calibration (const lens_settings &p, const operation_frame &frame);
  std::array<float, 6> coordinates (pixel_point q) const;
  std::array<float, 4> gain (pixel_point q) const;
  frame_change geometry (input_area bounds) const;
  input_area needs (input_area bounds, output_area window) const;
};

radial_profile embedded_profile (const lens_settings &p,
                                 const lens_correction &data,
                                 pixel_rect bounds, pixel_point center,
                                 float inv_radius);
}
