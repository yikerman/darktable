/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/blurs/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
struct margins_settings;
struct quarter_turn_settings;
image_buffer blurs (device_chain &, const image_buffer &,
                    const blurs_settings &, const operation_context &);
image_buffer crop (device_chain &, const image_buffer &, const crop_settings &,
                   const operation_context &);
image_buffer exposure (device_chain &, const image_buffer &,
                       const exposure_settings &, const operation_context &);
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
  return name == "blurs"      ? erased_kernel<ops::blurs>::run
         : name == "crop"     ? erased_kernel<ops::crop>::run
         : name == "exposure" ? erased_kernel<ops::exposure>::run
         : name == "margins"  ? erased_kernel<ops::margins>::run
                              : erased_kernel<ops::quarter_turn>::run;
}

operation_report *
report_for (std::string_view)
{
  return nullptr;
}

operation_resolver *
resolver_for (std::string_view)
{
  return nullptr;
}
}
