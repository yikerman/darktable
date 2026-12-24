/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/analysis.h"
#include "develop/render/sensor.h"

namespace dt
{
struct render_input
{
  source_id source;
  image_buffer pixels;
  std::size_t first_step = 0;
  std::optional<camera_profile> camera{};
  std::optional<image_buffer> detail{};
};

struct evaluated_image
{
  image_buffer pixels;
  std::optional<image_buffer> plane;
  std::optional<image_buffer> detail{};
  std::vector<observation> observations{};
};

// the caller owns decoding. the evaluation has no live catalog or session
evaluated_image evaluate_cpu(const prepared_render &plan, const render_input &input,
                             const std::map<revision_id, render_input> &secondary = {},
                             std::size_t retained_limit = 512u * 1024 * 1024);
}
