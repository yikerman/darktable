/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/operation.h"

namespace dt::ops
{
struct crop_settings;
struct margins_settings;
struct quarter_turn_settings;
image_buffer crop (device_chain &, const image_buffer &, const crop_settings &,
                   const operation_context &);
image_buffer margins (device_chain &, const image_buffer &,
                      const margins_settings &, const operation_context &);
image_buffer quarter_turn (device_chain &, const image_buffer &,
                           const quarter_turn_settings &,
                           const operation_context &);
}

namespace dt
{
operation_kernel &
kernel_for (std::string_view name)
{
  return name == "crop"      ? erased_kernel<ops::crop>::run
         : name == "margins" ? erased_kernel<ops::margins>::run
                             : erased_kernel<ops::quarter_turn>::run;
}
}
