/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// stands in for the generated list of operations
#include "ir/edit_binding.h"

namespace dt::ops
{
extern const operation_spec crop_spec, margins_spec, quarter_turn_spec;
}

namespace dt
{
std::span<const operation_spec *const>
operations ()
{
  static const operation_spec *const entries[]{ &ops::crop_spec,
                                                &ops::margins_spec,
                                                &ops::quarter_turn_spec };
  return entries;
}
}
