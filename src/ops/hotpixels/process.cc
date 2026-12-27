/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/hotpixels/process.h"
#include "kernels/hotpixels.h"
#include "kernels/hotpixels_count.h"
#include "kernels/hotpixels_mark.h"
#include "runtime/mosaic.h"
#include "runtime/spatial.h"

namespace dt::ops
{
image_buffer
hotpixels (device_chain &chain, const image_buffer &input,
           const hotpixels_settings &p, const operation_context &context)
{
  if (p.strength == 0)
    return input;
  if (context.reading)
    context.reading->emplace (
        hotpixels_count (chain, input, p, context, context.window));
  const auto pattern = context.frame.monochrome
                           ? mosaic_pattern{}
                           : mosaic_pattern (*context.frame.facts);
  const auto [d, e, f] = pattern.words;
  auto output
      = chain.allocate (context.window, input.format (), input.grid ());
  const auto &kernel
      = p.preview_variant () && context.purpose == render_purpose::preview
            ? kernels::hotpixels_mark
            : kernels::hotpixels;
  chain.submit (kernel, input, pattern.filters, d, e, f, p.threshold,
                p.strength * .5f, p.permissive ? 3 : 4, output);
  return output;
}

std::uint32_t
hotpixels_count (device_chain &chain, const image_buffer &input,
                 const hotpixels_settings &p, const operation_context &context,
                 output_area window)
{
  if (p.strength == 0)
    return 0;
  const auto pattern = context.frame.monochrome
                           ? mosaic_pattern{}
                           : mosaic_pattern (*context.frame.facts);
  const auto [d, e, f] = pattern.words;
  const auto domain = window_of (chain, input, window);
  const auto count = chain.array<std::uint32_t> ({});
  chain.submit (kernels::hotpixels_count, input, pattern.filters, d, e, f,
                p.threshold, p.strength * .5f, p.permissive ? 3 : 4, domain,
                count);
  chain.read_host (count);
  return (*count) ();
}
}
