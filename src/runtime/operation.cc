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
                 const bound_operation &op, const operation_context &context)
{
  pre (context.frame.facts);
  const auto &spec = *op.spec;
  const bool plane = spec.geometry
                     && (input.format ().role == channel_role::coverage
                         || (spec.output_effect
                             && input.format ().role == channel_role::gamut));
  const pixel_rect frame = context.frame.bounds;
  if (!contains (frame, input.bounds ())
      || context.frame.scale != input.grid ().scale)
    throw std::invalid_argument ("operation window outside input frame");
  if ((input.format ().model
           != spec.formats (context.frame.facts->kind ()).model
       && !plane)
      || (spec.geometry
              ? !contains (op.geometry (context.frame).bounds, context.window)
              : context.window != tag<space::output> (input.bounds ()))
      || (spec.uses_target && !context.delivery)
      || (op.histogram () && !context.histogram))
    throw std::invalid_argument ("operation input requirements not met");
  return kernel_for (spec.name) (chain, input, op.settings, context);
}

device_result<image_buffer>
run_operation (const image_buffer &input, const bound_operation &op,
               const operation_context &context, backend target,
               const memory_budget &budget, std::stop_token stop)
{
  const auto pixels = input.raw ()->number_of_elements () / input.channels ();
  const auto bytes = op.scratch (pixels, context.frame);
  const auto managed
      = op.memory (context.frame).managed_bytes_per_pixel * pixels;
  const auto scratch = budget.reserve (bytes - managed, stop);
  return run_device (
      target, budget, stop, [&] (device_chain &chain)
        { return apply_operation (chain, input, op, context); });
}
}
