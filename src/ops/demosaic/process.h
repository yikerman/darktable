/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/edit.h"
#include "ir/prepare.h"
#include "runtime/device.h"
#include "runtime/mosaic.h"

namespace dt
{
// contribution of each sensor color to the output, one column per color
using sensor_columns = std::array<float, 12>;
inline constexpr sensor_columns camera_rgb{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };

struct demosaic_reach
{
  int radius = 0; // negative for the complete sensor
  std::size_t bytes_per_pixel = 0;
};
demosaic_reach demosaic_support (const demosaic &params, bool detail);
float capture_sensitivity (const input_facts &facts);
void resolve_sensor (prepared_mosaic &sensor, const input_facts &facts,
                     std::stop_token stop);

// three-color sensors stay in camera RGB. four colors are combined by the
// given columns.
image_buffer reconstruct (device_chain &chain, const image_buffer &mosaic,
                          const input_facts &facts, const demosaic &params,
                          const white_balance &balance, sample_format output,
                          const sensor_columns &columns = camera_rgb);
}
