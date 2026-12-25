/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "runtime/operation.h"

namespace dt::cases
{
inline operation_frame
frame_of (pixel_rect bounds, double scale = 1)
{
  static const input_facts facts{};
  return { tag<space::input> (bounds), scale, &facts };
}

// an operation on an image that covers its frame, or a part of the given one
inline operation_context
context_of (const image_buffer &input, std::optional<pixel_rect> frame = {},
            dt_colorspaces_color_profile_type_t working
            = DT_COLORSPACE_LIN_REC709)
{
  return { .frame
           = frame_of (frame.value_or (input.bounds ()), input.grid ().scale),
           .window = tag<space::output> (input.bounds ()),
           .working = working };
}

inline device_result<image_buffer>
apply (const operation_values &op, const image_buffer &input, backend device,
       const memory_budget &budget, std::optional<pixel_rect> frame = {})
{
  return run_operation (input, present (bind_operation (op)),
                        context_of (input, frame), device, budget);
}

inline std::size_t
scratch (const operation_values &op, std::size_t pixels, pixel_rect frame,
         double scale = 1)
{
  return present (bind_operation (op))
      .scratch (pixels, frame_of (frame, scale));
}

inline pixel_rect
needs (const operation_values &op, pixel_rect frame, pixel_rect window,
       double scale = 1)
{
  return present (bind_operation (op))
      .needs (frame_of (frame, scale), tag<space::output> (window));
}

// how far the sample in the middle of a frame looks to the left
inline int
reach (const operation_values &op, int width, int height, double scale = 1)
{
  const pixel_rect frame{ 0, 0, width, height },
      center{ width / 2, height / 2, 1, 1 };
  return center.x - needs (op, frame, center, scale).x;
}
}
