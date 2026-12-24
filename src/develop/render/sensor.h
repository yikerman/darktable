/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/prepare.h"
#include "imageio/input.h"

namespace dt
{
// XYZ D50 relative to Y=1. matrix columns are contiguous as in working_profile.
struct camera_profile
{
  std::array<float, 9> to_xyz;
  std::optional<std::array<float, 3>> as_shot_neutral;
};

struct sensor_image
{
  image_buffer pixels;
  std::optional<image_buffer> detail;
  camera_profile camera;
  std::size_t next_step; // index in prepared_stage::steps, immediately after demosaic
};

image_buffer normalize_bayer(const decoded_image &input);
image_buffer apply_white_balance(const image_buffer &input, white_balance wb, bayer_pattern cfa);
sensor_image render_sensor(const prepared_stage &stage, const decoded_image &input, bool want_detail = false,
                           std::optional<pixel_rect> window = {});

std::array<float, 3> camera_illuminant(const camera_profile &camera, white_balance effective);
image_buffer apply_calibration(const image_buffer &input, dt_colorspaces_color_profile_type_t working,
                               const calibration &params, const std::optional<white_balance> &followed_balance,
                               const camera_profile &camera);
}
