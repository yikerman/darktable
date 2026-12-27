/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/profile_gamma.h"
#include "kernels/profile_log.h"
#include "ops/profile_gamma/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
profile_gamma (device_chain &chain, const image_buffer &input,
               const profile_gamma_settings &p, const operation_context &)
{
  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  if (p.mode == transfer_mode::logarithmic)
    chain.submit (kernels::profile_log, input, p.grey_point / 100,
                  p.shadows_range, p.dynamic_range, output);
  else
    chain.submit (kernels::profile_gamma, input, p.linear, p.gamma, output);
  return output;
}
}
