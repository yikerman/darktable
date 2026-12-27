/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "kernels/grain.h"
#include "ops/grain/settings.h"
#include "runtime/operation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace dt::ops
{
static std::uint32_t
_seed (const operation_context &context)
{
  // a fixed byte order keeps the phase independent of the machine
  std::uint32_t prefix = 0;
  for (const auto byte : std::span (context.source.bytes).first<4> ())
    prefix = (prefix << 8) | byte;
  // the decoder's active width is fixed when a proxy rounds its frame
  const int width
      = context.frame.facts ? context.frame.facts->active.width : 0;
  const auto phases = std::max<std::int64_t> (1, 3LL * width / 10);
  return prefix % std::uint32_t (phases);
}

image_buffer
grain (device_chain &chain, const image_buffer &input, const grain_settings &p,
       const operation_context &context)
{
  if (p.strength == 0)
    return input;

  const auto [scale, offset_x, offset_y] = input.grid ();
  const auto frame = context.frame.bounds;
  const double seed = p.seed >= 0 ? double (p.seed) : _seed (context);
  const double zoom = (1. + 8 * p.scale / 100.) / 800.;
  const double size = std::min (frame.width, frame.height);
  constexpr std::array octaves{ .4910, .9441, 1.7280 };
  std::array<float, octaves.size ()> frequency, phase_x, phase_y;
  for (std::size_t i = 0; i < octaves.size (); ++i)
    {
      const double octave = octaves[i] / zoom;
      const double step = octave / size;
      frequency[i] = step;
      // converting grid centers to pixel coordinates cancels at unit scale
      // adding 768 along either axis translates the skewed lattice by full
      // periods
      phase_x[i] = std::remainder (
          seed * octave + (.5 + (offset_x - .5) * scale) * step, 768.);
      phase_y[i]
          = std::remainder ((.5 + (offset_y - .5) * scale) * step, 768.);
    }
  const int samples = std::abs (scale - 1.) > .01 ? 21 : 1;
  const float delta
      = 2.f * std::exp (p.midtones_bias / 100.f * std::log (.0001f));
  return invoke_image (chain, input.bounds (), input.format (), input.grid (),
                       kernels::grain, input, frequency[0], frequency[1],
                       frequency[2], phase_x[0], phase_x[1], phase_x[2],
                       phase_y[0], phase_y[1], phase_y[2],
                       p.strength / 100.f * .15f, delta, samples,
                       grain_settings::response_size);
}
}
