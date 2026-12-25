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
image_buffer
exposure (device_chain &chain, const image_buffer &input,
          const exposure_settings &p, const operation_context &context)
{
  std::optional<float> measured;
  if (p.deflicker)
    measured = deflicker_ev (*context.histogram, p.percentile, p.target);
  const auto [black, scale]
      = resolve_exposure (p, camera_exposure (*context.frame.facts), measured);
  return invoke_image (&chain, input.bounds (), input.format (), input.grid (),
                       kernels::exposure, input, black, scale);
}
}
