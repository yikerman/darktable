/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "core/bound_target.h"
#include "core/decoded_image.h"
#include "ir/edit_binding.h"
#include "runtime/device.h"

namespace dt
{
struct operation_context
{
  const operation_values &params;
  operation_frame frame; // of the complete input
  dt_colorspaces_color_profile_type_t working;
  const bound_target *delivery = nullptr;
  const std::map<asset_id, pinned_asset> *assets = nullptr;
  const input_facts *sensor = nullptr;
  // what to compute of the new frame, for an operation with geometry. every
  // other operation gives the samples that it is given
  output_area window{};
  const operation_fields *view = nullptr; // valid for operation_spec::view
};

using operation_kernel = image_buffer (device_chain &, const image_buffer &,
                                       const operation_context &);

// from the generated list of src/ops, like operations()
operation_kernel &kernel_for (std::string_view name);
image_buffer apply_operation (device_chain &chain, const image_buffer &input,
                              const operation_context &context);
// the same in a chain of its own
device_result<image_buffer> run_operation (const image_buffer &input,
                                           const operation_context &context,
                                           backend target,
                                           const memory_budget &budget,
                                           std::stop_token stop = {});
}
