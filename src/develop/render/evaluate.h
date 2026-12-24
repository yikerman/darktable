/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/render/prepare.h"

namespace dt
{
struct render_input
{
  source_id source;
  image_buffer pixels;
};

struct evaluated_image
{
  image_buffer pixels;
  std::optional<image_buffer> plane;
};

// the caller owns decoding. the evaluation has no live catalog or session
evaluated_image evaluate_cpu(const prepared_render &plan, const render_input &input,
                             const std::map<revision_id, render_input> &secondary = {},
                             std::size_t retained_limit = 512u * 1024 * 1024);
}
