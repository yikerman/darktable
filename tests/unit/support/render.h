/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "ops/rawprepare/settings.h"
#include "runtime/photo.h"

namespace dt::cases
{
// an original of these RGB samples, without a file
inline decoded_image
rgb_original (source_id source, const image_buffer &pixels,
              dt_colorspaces_color_profile_type_t working
              = DT_COLORSPACE_LIN_REC709)
{
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.working = working;
  facts.full = facts.active = pixels.bounds ();
  return { source, facts, pixels };
}

// the plan for a request whose stages all start with this original
inline prepared_render
plan (request_ptr request, const decoded_image &original)
{
  return prepare_render (std::move (request), [&] (const edit &)
                           { return original_frame (original); });
}

// an operation on the complete mosaic of an original
inline image_buffer
on_sensor (const operation_values &op, const image_buffer &input,
           const decoded_image &original, backend device = backend::cpu)
{
  const auto bound = present (bind_operation (op));
  const operation_frame frame{ tag<space::input> (input.bounds ()), 1,
                               &original.facts };
  return run_operation (input, bound,
                        { .frame = frame,
                          .window = bound.geometry (frame).bounds,
                          .working = DT_COLORSPACE_LIN_REC709 },
                        device, memory_budget (SIZE_MAX))
      .pixels;
}

// gains that leave the colors of a sensor as they are
inline constexpr std::array<float, 4> unbalanced{ 1, 1, 1, 1 };

// the complete plane of a sensor as numbers
inline image_buffer
sensor_codes (const decoded_image &original)
{
  if (!original.integer_mosaic ())
    return std::get<image_buffer> (original.pixels);
  const auto &codes = original.raw ();
  const auto r = codes.bounds ();
  auto samples = image_buffer::allocate (r, codes.format ());
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      samples (x, y) = codes (x, y);
  return samples;
}

// the sensor's samples as fractions between black and white
inline image_buffer
normalized (const decoded_image &original)
{
  return on_sensor (rawprepare_settings{ unbalanced }, sensor_codes (original),
                    original);
}
}
