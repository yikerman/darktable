/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "ir/prepare.h"
#include "runtime/device.h"
#include "runtime/mosaic.h"

namespace dt
{
// XYZ D50 relative to Y=1, one contiguous column per sensor color as in
// working_profile. the fourth is zero for three-color sensors.
struct camera_profile
{
  std::array<float, 12> to_xyz{};
  std::optional<std::array<float, 4>> as_shot_neutral;
};

struct sensor_image
{
  image_buffer pixels;
  std::optional<image_buffer> detail;
  camera_profile camera;
  std::size_t
      next_step; // index in prepared_stage::steps, immediately after demosaic
};

struct sensor_execution
{
  backend device = backend::cpu;
  std::size_t limit = SIZE_MAX;
  std::stop_token stop{};
  device_stats *stats = nullptr;
};

image_buffer normalize_mosaic (const decoded_image &input);
image_buffer apply_white_balance (const image_buffer &input, white_balance wb,
                                  mosaic_pattern cfa);
void prepare_sensor (prepared_stage &stage, const decoded_image &input,
                     const decode_admission &admit,
                     const decode_admission &scratch, std::stop_token stop);
sensor_image render_sensor (const prepared_stage &stage,
                            const decoded_image &input,
                            bool want_detail = false,
                            std::optional<pixel_rect> window = {},
                            sensor_execution execution = {});

std::array<float, 3> camera_illuminant (const camera_profile &camera,
                                        white_balance effective);
image_buffer
apply_calibration (const image_buffer &input,
                   dt_colorspaces_color_profile_type_t working,
                   const calibration &params,
                   const std::optional<white_balance> &followed_balance,
                   const camera_profile &camera);
}
