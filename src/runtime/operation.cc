/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/operation.h"

namespace dt
{
device_result<image_buffer>
run_operation (const image_buffer &input, const operation_context &context,
               backend target, const memory_budget &budget,
               std::stop_token stop)
{
  const auto &spec = operation (context.params.name);
  const auto frame = context.domain, window = input.bounds ();
  frame.validate ();
  if (window.x < frame.x || window.y < frame.y
      || window.x + window.width > frame.x + frame.width
      || window.y + window.height > frame.y + frame.height)
    throw std::invalid_argument ("operation window outside input frame");
  const bool plane
      = spec.geometry && input.format ().role == channel_role::coverage;
  if (!valid_operation (context.params)
      || (input.format ().model != spec.model && !plane)
      || spec.geometry.has_value () != context.output.has_value ()
      || (spec.uses_target && !context.delivery)
      || (spec.model == color_model::none && !context.sensor))
    throw std::invalid_argument ("operation input requirements not met");

  const auto &kernel = kernel_for (context.params.name);
  const auto pixels = input.raw ()->number_of_elements () / input.channels ();
  const operation_grid grid{ frame.width, frame.height, input.grid ().scale };
  const auto bytes = operation_scratch (context.params, pixels, grid);
  const auto managed
      = support_for (context.params, grid).managed_bytes_per_pixel * pixels;
  const auto scratch = budget.reserve (bytes - managed, stop);
  return run_device (target, budget, stop, [&] (device_chain &chain)
                       { return kernel (chain, input, context); });
}
}
