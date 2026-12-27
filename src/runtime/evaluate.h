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
  // before each step and after the last, then the window after the optional
  // resize before output effects. empty for complete frames
  std::vector<pixel_rect> windows{};
};

struct evaluated_image
{
  image_buffer pixels;
  std::optional<image_buffer> plane;
  std::optional<image_buffer> detail{};
  std::vector<observation> observations{};
  std::optional<image_buffer> channel{};
  // present after the output effects. a CMYK target still holds linear
  // Rec.2020
  std::optional<bound_target> output{};
  operation_readings readings{};
};

operation_context context_of (const prepared_render &plan,
                              const prepared_stage &stage,
                              const prepared_step &step, pixel_rect window);

// all stages in one chain on the device of the plan, the root last. a tile has
// one stage, with the windows that it needs. the caller owns decoding, and the
// samples outlive the call. the evaluation has no live catalog or session.
// images of the chain take their memory from the budget
device_result<evaluated_image>
evaluate (const prepared_render &plan,
          const std::function<render_input (const prepared_stage &)> &load,
          pixel_rect region,
          const memory_budget &budget = memory_budget (SIZE_MAX));
}
