/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/colorchecker.h"
#include "runtime/operation.h"
#include "settings.h"

#include <algorithm>

namespace dt::ops
{
image_buffer
colorchecker (device_chain &chain, const image_buffer &input,
              const operation_context &context)
{
  const auto patches = checker_patches (context.params);
  const auto coefficients = chart::checker_table (patches);
  auto table = std::make_shared<Halide::Runtime::Buffer<float>> (
      int (coefficients.size ()));
  std::ranges::copy (coefficients, table->data ());
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::colorchecker, input, table, int (patches.size ()),
                output);
  return output;
}
}
