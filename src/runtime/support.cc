/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/support.h"
#include "kernels/blurs_convolve.h"
#include "kernels/clone_patch.h"
#include "kernels/seeded_noise.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
input_area
required_input (const settings &params, const operation_frame &frame,
                output_area window)
{
  if (!contains (change_of_frame (params, frame).bounds, window))
    throw std::invalid_argument ("request outside frame");
  if (const auto *op = std::get_if<operation_values> (&params))
    return present (bind_operation (*op)).needs (frame, window);
  if (const auto *filter = std::get_if<blur> (&params))
    return around (window, filter->radius, frame);
  if (const auto *patch = std::get_if<clone_patch> (&params))
    {
      const input_area source{ patch->source_x, patch->source_y, patch->width,
                               patch->height };
      if (!contains (frame.bounds, source))
        throw std::invalid_argument ("clone source outside frame");
      const auto same = next (window);
      auto hit = intersection (
          same, { patch->x, patch->y, patch->width, patch->height });
      if (!hit)
        return same;
      return hull (same, { source.x + (hit->x - patch->x),
                           source.y + (hit->y - patch->y), hit->width,
                           hit->height });
    }
  if (std::holds_alternative<exposure> (params)
      || std::holds_alternative<color_contrast> (params)
      || std::holds_alternative<seeded_noise> (params)
      || std::holds_alternative<calibration> (params)
      || std::holds_alternative<white_balance> (params)
      || std::holds_alternative<sigmoid_settings> (params))
    return next (window);
  return frame.bounds;
}

static void
_check_window (const image_buffer &input, pixel_rect output)
{
  if (input.format ().model != color_model::rgb
      || intersection (input.bounds (), output) != output)
    throw std::invalid_argument ("expected an RGB window");
}

image_buffer
apply_blur (const image_buffer &input, blur params, pixel_rect output,
            device_chain *chain)
{
  _check_window (input, output);
  if (params.radius < 1)
    throw std::invalid_argument ("invalid filter radius");
  auto taps = std::make_shared<Halide::Runtime::Buffer<float>> (27);
  int i = 0;
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x)
      {
        (*taps) (i++) = x * params.radius;
        (*taps) (i++) = y * params.radius;
        (*taps) (i++) = (x ? .25f : .5f) * (y ? .25f : .5f);
      }
  return invoke_image (chain, output, input.format (), input.grid (),
                       kernels::blurs_convolve, input, taps);
}

image_buffer
apply_clone (const image_buffer &input, clone_patch p, pixel_rect output,
             device_chain *chain)
{
  _check_window (input, output);
  return invoke_image (chain, output, input.format (), input.grid (),
                       kernels::clone_patch, input, p.x, p.y, p.width,
                       p.height, p.source_x, p.source_y);
}

image_buffer
apply_noise (const image_buffer &input, seeded_noise params, pixel_rect output,
             device_chain *chain)
{
  _check_window (input, output);
  return invoke_image (chain, output, input.format (), input.grid (),
                       kernels::seeded_noise, input, params.seed,
                       params.amplitude);
}
}
