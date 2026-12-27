/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/decoded_image.h"
#include "kernels/exposure.h"
#include "ops/exposure/edit.h"
#include "runtime/analysis.h"
#include "runtime/operation.h"

namespace dt::ops
{
exposure_settings
exposure_resolve (const exposure_settings &p, const operation_context &context)
{
  auto resolved = p;
  if (p.deflicker)
    resolved.measured
        = deflicker_ev (*context.histogram, p.percentile, p.target);
  return resolved;
}

image_buffer
exposure (device_chain &chain, const image_buffer &input,
          const exposure_settings &p, const operation_context &context)
{
  const auto measured = p.deflicker && !p.measured
                            ? exposure_resolve (p, context).measured
                            : p.measured;
  if (context.reading && measured)
    context.reading->emplace (*measured);
  const auto [black, scale]
      = resolve_exposure (p, camera_exposure (*context.frame.facts), measured);
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::exposure, input, black, scale);
}
}
