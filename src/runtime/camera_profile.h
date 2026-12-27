/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/decoded_image.h"
#include "ir/edit.h"

#include <HalideBuffer.h>
#include <memory>
#include <variant>

namespace dt
{
class device_chain;

// the profile that an edit gives to a sensor with three colors, in place of
// the camera matrix. it is prepared once and used for any part of the picture
struct camera_profile
{
  // each takes a balanced sensor to the working space
  using linear = std::array<float, 9>; // columns
  struct look
  {
    linear to_prophoto, to_working;
    std::shared_ptr<Halide::Runtime::Buffer<float>> map;
    bool encoded;
    bool hdr = false;
  };
  // a cmsHTRANSFORM. it runs on the host
  using tables = std::shared_ptr<void>;

  struct encoded
  {
    dt_colorspaces_color_profile_type_t type;
    linear matrix;
  };
  std::variant<linear, look, tables, encoded> colors;
  // what the scene was lit with, as XYZ relative to Y=1, or nothing if the
  // file has no neutral or none that a light can have
  std::optional<std::array<float, 3>> illuminant{};

  // the gains are those that balance the sensor
  camera_profile (const input_facts &facts, const input_color &chosen,
                  const std::map<asset_id, pinned_asset> &assets,
                  dt_colorspaces_color_profile_type_t working,
                  const sensor_levels &gains);
};

image_buffer apply_profile (device_chain &chain, const image_buffer &sensor,
                            const camera_profile &profile);
}
