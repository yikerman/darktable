/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/nlmeans.h"
#include "ops/nlmeans/search.h"
#include "ops/nlmeans/settings.h"
#include "runtime/operation.h"

namespace dt::ops
{
image_buffer
nlmeans (device_chain &chain, const image_buffer &input,
         const nlmeans_settings &p, const operation_context &context)
{
  const nlmeans_search search (p.radius, context.frame.scale);
  if (!search.reach)
    return input;

  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  chain.submit (kernels::nlmeans, input, search.patch, search.logical_radius,
                search.reach, search.scale, 3000.f / (1.f + p.strength),
                std::max (.0001f, p.luma), std::max (.0001f, p.chroma),
                output);
  return output;
}
}
