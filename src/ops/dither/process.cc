/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/dither/process.h"
#include "kernels/dither_diffuse.h"
#include "kernels/dither_quantize.h"
#include "kernels/dither_random.h"

#include <algorithm>
#include <cmath>

namespace dt::ops
{
struct diffusion_palette
{
  int steps, limit;
  bool gray;

  int
  at_scale (double scale) const
  {
    const auto factor = std::floor (1. + std::log2 (1. / scale));
    return int (
        std::clamp (steps * factor * factor, double (steps), double (limit)));
  }
};

static constexpr diffusion_palette palettes[]
    = { { 1, 255, true },  { 1, 3, false },     { 3, 3, true },
        { 3, 3, false },   { 15, 255, true },   { 15, 15, false },
        { 63, 255, true }, { 255, 255, false }, { 65535, 65535, false } };

image_buffer
dither_output (device_chain &chain, const image_buffer &input,
               const dither_settings &p, const operation_frame &frame,
               const render_options &options)
{
  const bool exporting = options.purpose == render_purpose::export_file;
  const bool automatic = p.method == dither_method::automatic;
  if (automatic && !automatic_diffusion (options))
    return input;

  auto output
      = chain.allocate (input.bounds (), input.format (), input.grid ());
  if (p.method == dither_method::random)
    chain.submit (kernels::dither_random, input, frame.bounds.x,
                  frame.bounds.y, frame.bounds.width,
                  std::exp2 (p.damping / 10.f), output);
  else if (automatic || explicit_diffusion (p.method))
    {
      const int auto_steps
          = automatic ? (1 << sample_bits (options.depth)) - 1 : 0;
      const auto palette
          = automatic
                ? diffusion_palette{ auto_steps, auto_steps, false }
                : palettes[int (p.method) - int (dither_method::fs1_gray)];
      const auto steps
          = float (exporting ? palette.steps : palette.at_scale (frame.scale));
      if (frame.bounds.width < 3 || frame.bounds.height < 3)
        chain.submit (kernels::dither_quantize, input, steps, 1.f / steps, 1,
                      int (palette.gray), output);
      else
        {
          pre (input.bounds () == pixel_rect (frame.bounds));
          const bool paired_preview
              = options.purpose == render_purpose::preview
                && options.quality == render_quality::proxy;
          const int paired
              = paired_preview ? (frame.bounds.height - 1) & ~1 : -1;
          chain.submit (kernels::dither_diffuse, input, steps, 1.f / steps,
                        int (palette.gray), paired, output);
        }
    }
  else
    {
      const auto steps
          = float (int (p.method) - int (dither_method::posterize2) + 1);
      chain.submit (kernels::dither_quantize, input, steps, 1.f / steps, 0, 0,
                    output);
    }
  return output;
}

image_buffer
dither (device_chain &chain, const image_buffer &input,
        const dither_settings &p, const operation_context &context)
{
  const render_options preview{};
  const auto &frame = context.frame;
  return dither_output (chain, input, p, frame,
                        frame.render ? *frame.render : preview);
}
}
