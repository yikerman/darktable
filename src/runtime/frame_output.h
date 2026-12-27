/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/evaluate.h"

namespace dt
{
// linear RGB, straight alpha or padding, 1.0 at reference white
struct render_frame
{
  image_buffer pixels;
  bound_target delivery;
  std::optional<display_targets> display;
  dt_colorspaces_color_profile_type_t encoding; // linear primaries of pixels
  // the monitor codes cannot be recovered exactly from a round trip through
  // its LUT
  std::optional<image_buffer> monitor_codes{};
  std::vector<observation> observations{};
  std::optional<image_buffer> channel{};
  bool mask_displayed = false;
  operation_readings readings{};

  const bound_target &
  target () const
  {
    return display ? display->monitor : delivery;
  }
};

image_buffer output_rgb (const render_request &request,
                         const image_buffer &working);
image_buffer working_rgb (const render_request &request,
                          const image_buffer &output);
enum class xyz_encoding
{
  icc_d50,
  cicp_e
};
image_buffer delivery_channels (const render_request &request,
                                const evaluated_image &image,
                                xyz_encoding xyz = xyz_encoding::icc_d50);
render_frame make_frame (const render_request &request,
                         const evaluated_image &image);
image_buffer encode_frame (const render_frame &frame);
mask_band pick_band (const image_buffer &channel, mask_channel component,
                     pixel_rect region, float boost = 0);
}
