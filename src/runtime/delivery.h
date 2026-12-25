/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/frame_output.h"

namespace dt
{
struct sigmoid_curve
{
  float white, relation, fog, film_power, paper_power, black;
};

sigmoid_curve prepare_sigmoid (const bound_target &target,
                               sigmoid_settings settings = {});
image_buffer apply_sigmoid_ratio (const image_buffer &input,
                                  const bound_target &target,
                                  sigmoid_settings settings = {});

enum class gamut_flag : std::uint8_t
{
  inside,
  bright,
  dark,
  saturated
};
sample_buffer<std::uint8_t>
gamut_flags (const image_buffer &input,
             dt_colorspaces_color_profile_type_t working,
             const bound_target &target, float lower = 0, float upper = 1);

encoded_image deliver_pixels (const render_request &request,
                              const evaluated_image &image);
}
