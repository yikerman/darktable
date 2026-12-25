/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/operation.h"

namespace dt
{
image_buffer
apply_operation (device_chain &chain, const image_buffer &input,
                 const operation_context &context)
{
  const auto &spec = operation (context.params.name);
  const bool plane
      = spec.geometry && input.format ().role == channel_role::coverage;
  const pixel_rect frame = context.frame.bounds;
  if (!contains (frame, input.bounds ())
      || context.frame.scale != input.grid ().scale)
    throw std::invalid_argument ("operation window outside input frame");
  if (!valid_operation (context.params)
      || (input.format ().model != spec.model && !plane)
      || bool (spec.geometry) != (context.window != output_area{})
      || (spec.uses_target && !context.delivery)
      || (spec.model == color_model::none && !context.sensor))
    throw std::invalid_argument ("operation input requirements not met");
  return kernel_for (context.params.name) (chain, input, context);
}

device_result<image_buffer>
run_operation (const image_buffer &input, const operation_context &context,
               backend target, const memory_budget &budget,
               std::stop_token stop)
{
  const auto pixels = input.raw ()->number_of_elements () / input.channels ();
  const auto bytes = operation_scratch (context.params, pixels, context.frame);
  const auto managed
      = memory_for (context.params, context.frame).managed_bytes_per_pixel
        * pixels;
  const auto scratch = budget.reserve (bytes - managed, stop);
  return run_device (target, budget, stop, [&] (device_chain &chain)
                       { return apply_operation (chain, input, context); });
}
}
