/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/frame_output.h"

namespace dt
{
struct sigmoid_curve
{
  float white, relation, fog, film_power, paper_power, black;
};

sigmoid_curve prepare_sigmoid(const bound_target &target, sigmoid_settings settings = {});
image_buffer apply_sigmoid_ratio(const image_buffer &input, const bound_target &target,
                                 sigmoid_settings settings = {});

enum class gamut_flag : std::uint8_t { inside, bright, dark, saturated };
sample_buffer<std::uint8_t> gamut_flags(const image_buffer &input,
                                        dt_colorspaces_color_profile_type_t working,
                                        const bound_target &target, float lower = 0, float upper = 1);

// ITU-T H.273, RGB matrix coefficients and full range before a codec's YUV conversion
struct cicp_tags
{
  int primaries, transfer, matrix = 0, full_range = 1;
  bool operator==(const cicp_tags &) const = default;
};

using coded_pixels = std::variant<image_buffer, sample_buffer<std::uint8_t>, sample_buffer<std::uint16_t>>;

struct encoded_image
{
  coded_pixels pixels;
  std::optional<pinned_asset> icc;
  std::optional<cicp_tags> cicp;
  // integer codes are right-aligned. float encoders consume unclamped float32.
  precision depth;
  dt_iop_color_intent_t intent;
  bool linear_rgb = false;
};

std::optional<cicp_tags> output_cicp(const bound_target &target);
std::optional<pinned_asset> output_icc(const bound_target &target);
encoded_image deliver_pixels(const render_request &request, const evaluated_image &image);
}
