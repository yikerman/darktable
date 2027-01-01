/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/evaluate.h"

#include <span>

namespace dt
{
struct frame_projection;

// simulated light in the image output space, before paper or monitor
struct scope_image
{
  image_buffer codes;
  bound_target target;
  std::optional<sample_buffer<std::uint16_t>> device{};
};

struct device_values
{
  int channels;
  std::array<float, 4> mean, minimum, maximum;
};

std::optional<device_values> pick_device (const scope_image &samples,
                                          pixel_rect region);

image_buffer scope_primaries (const scope_image &samples);
image_buffer scope_linear (const scope_image &samples,
                           dt_colorspaces_color_profile_type_t destination);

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
  std::optional<image_buffer> warnings{}; // marked monitor codes
  std::optional<scope_image> scope{};
  bool exceeds_display_gamut = false;
  std::shared_ptr<const frame_projection> projection{};

  std::optional<float> limited_peak () const;

  const bound_target &
  target () const
  {
    return display ? display->monitor : delivery;
  }
};

std::optional<image_buffer> output_gamut (const render_request &request,
                                          const image_buffer &working);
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
                         const evaluated_image &image,
                         bool check_display = false);
render_frame make_frame (const render_request &request,
                         const evaluated_image &image,
                         const decoded_image *original,
                         std::stop_token stop = {},
                         bool check_display = false);
image_buffer encode_frame (const render_frame &frame);
image_buffer warning_palette (const display_targets &display,
                              std::span<const std::array<float, 4>> colors);
mask_band pick_band (const image_buffer &channel, mask_channel component,
                     pixel_rect region, float boost = 0);
}
