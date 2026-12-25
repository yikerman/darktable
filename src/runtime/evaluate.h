/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/prepare.h"
#include "runtime/analysis.h"
#include "runtime/device.h"
#include "runtime/operation.h"

namespace dt
{
// the samples that a stage starts with
struct render_input
{
  image_buffer pixels;
  std::size_t first_step = 0; // in prepared_stage::steps
  // the window before each step and after the last. empty for complete frames
  std::vector<pixel_rect> windows{};
};

struct evaluated_image
{
  image_buffer pixels;
  std::optional<image_buffer> plane;
  std::optional<image_buffer> detail{};
  std::vector<observation> observations{};
};

operation_context context_of (const prepared_render &plan,
                              const prepared_stage &stage,
                              const prepared_step &step, pixel_rect window);

// the root stage on a window of its input that includes its full support
evaluated_image evaluate_window (const prepared_render &plan,
                                 render_input input, pixel_rect region,
                                 device_stats *execution = nullptr,
                                 std::size_t device_limit = SIZE_MAX);

// all stages on complete frames. the caller owns decoding. the evaluation has
// no live catalog or session
evaluated_image evaluate_frame (
    const prepared_render &plan,
    const std::function<render_input (const prepared_stage &)> &load,
    std::size_t retained_limit = 512u * 1024 * 1024);
}
