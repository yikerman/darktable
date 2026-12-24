/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/operation.h"
#include "operation_kernels.inc"

namespace dt
{
device_result<image_buffer> run_operation(const image_buffer &input, const operation_context &context,
                                         backend target, const memory_budget &budget, std::stop_token stop)
{
  const auto &spec = operation(context.params.name);
  if(!valid_operation(context.params) || input.format().model != spec.model || (spec.uses_target && !context.delivery)
     || (spec.model == color_model::none && !context.sensor))
    throw std::invalid_argument("operation input requirements not met");

  const auto &kernel = kernel_for(context.params.name);
  const auto scratch = budget.reserve(operation_scratch(context.params, input.raw()->number_of_elements()
                                                        / input.channels()), stop);
  return run_device(target, budget, stop, [&](device_chain &chain) {
    return kernel(chain, input, context);
  });
}
}
