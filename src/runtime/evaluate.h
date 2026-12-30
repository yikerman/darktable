/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ir/prepare.h"
#include "runtime/analysis.h"
#include "runtime/coverage.h"
#include "runtime/device.h"
#include "runtime/operation.h"

namespace dt
{
// the live values at an RGB step, after any grid and color changes
struct stage_pixels
{
  image_buffer current;
  operation_readings results;
  std::optional<image_buffer> detail{};
  coverage_planes planes{};
  std::map<instance_id, image_buffer> masks{};
  std::optional<image_buffer> channel{};
  std::optional<image_buffer> selection{};
  std::optional<bound_target> output{};
  std::optional<image_buffer> gamut{};
};

// the samples that a stage starts with
struct render_input
{
  image_buffer pixels;
  std::size_t first_step = 0; // in prepared_stage::steps
  // before each step and after the last, then the window after the optional
  // resize. empty for complete frames
  std::vector<pixel_rect> windows{};
  bool observe = true;
  const guide_lookup *guides = nullptr;
  // devices borrow the state for replay. the final host attempt consumes it
  stage_pixels *resume = nullptr;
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
  // clipping before encoding is irrecoverable after output effects
  std::optional<image_buffer> gamut{};
  std::map<instance_id, image_buffer> masks{};
};

operation_context context_of (const prepared_render &plan,
                              const prepared_stage &stage,
                              const prepared_step &step, pixel_rect window);

pixel_rect picker_window (const measurement_request &measurement,
                          pixel_rect bounds);
observation observe_pixels (device_chain &chain, const render_request &request,
                            const image_buffer &image,
                            const measurement_request &measurement,
                            const std::optional<bound_target> &output,
                            pixel_rect frame);

// evaluate the whole sensor up to the last operation that needs it
void retain_sensor (const prepared_render &plan, prepared_stage &stage,
                    image_buffer pixels, std::size_t end);

// a prefix stops on the operation grid, before final resizing and delivery
device_result<image_buffer> evaluate_prefix (const prepared_render &plan,
                                             const prepared_stage &prefix,
                                             const render_input &input,
                                             bool working, backend target,
                                             const memory_budget &budget);

device_result<stage_pixels> evaluate_band (const prepared_render &plan,
                                           const render_input &input,
                                           std::size_t end,
                                           const memory_budget &budget);

// all stages in one chain on the device of the plan, the root last. a tile has
// one stage, with the windows that it needs. the caller owns decoding, and the
// samples outlive the call. the evaluation has no live catalog or session.
// images of the chain take their memory from the budget
device_result<evaluated_image>
evaluate (const prepared_render &plan,
          const std::function<render_input (const prepared_stage &)> &load,
          pixel_rect region,
          const memory_budget &budget = memory_budget (SIZE_MAX),
          std::size_t workspace = 0);
}
