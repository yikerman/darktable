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
// the corners enclose the window, because straight lines remain straight. an
// output window beside the picture still receives the nearest sample
static pixel_rect
_source (const operation_geometry &geometry, const operation_values &params,
         pixel_rect frame, pixel_rect output, int radius)
{
  const double left = output.x - .5, top = output.y - .5;
  const double right = left + output.width, bottom = top + output.height;
  double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
  for (const auto corner : { pixel_point{ left, top },
                             { right, top },
                             { left, bottom },
                             { right, bottom } })
    {
      const auto p = geometry.reverse (params, frame, corner);
      x0 = std::min (x0, p.x);
      y0 = std::min (y0, p.y);
      x1 = std::max (x1, p.x);
      y1 = std::max (y1, p.y);
    }
  const auto from = [=] (double edge, int start, int extent)
    {
      return int (std::clamp<double> (std::floor (edge + .5 - radius), start,
                                      start + extent - 1.));
    };
  const auto to = [=] (double edge, int first, int end)
    {
      return int (std::clamp<double> (std::ceil (edge + .5 + radius),
                                      first + 1., end));
    };
  const int x = from (x0, frame.x, frame.width),
            y = from (y0, frame.y, frame.height);
  return { x, y, to (x1, x, frame.x + frame.width) - x,
           to (y1, y, frame.y + frame.height) - y };
}

pixel_rect
required_input (const settings &params, pixel_rect frame, pixel_rect output,
                double scale)
{
  if (intersection (output_frame (params, frame), output) != output)
    throw std::invalid_argument ("request outside frame");
  if (const auto *op = std::get_if<operation_values> (&params))
    if (const auto region = operation (op->name).region)
      return region (*op, frame, output, scale);
  if (std::holds_alternative<blur> (params)
      || std::holds_alternative<operation_values> (params))
    {
      const auto *filter = std::get_if<blur> (&params);
      const std::int64_t r
          = filter ? filter->radius
                   : support_for (std::get<operation_values> (params),
                                  { frame.width, frame.height, scale })
                         .radius;
      if (r < 0)
        return frame;
      if (const auto *geometry = geometry_of (params))
        return _source (*geometry, std::get<operation_values> (params), frame,
                        output, int (r));
      if (!r)
        return output;
      return grown (output, r, frame);
    }
  if (const auto *patch = std::get_if<clone_patch> (&params))
    {
      const pixel_rect source{ patch->source_x, patch->source_y, patch->width,
                               patch->height };
      if (intersection (frame, source) != source)
        throw std::invalid_argument ("clone source outside frame");
      auto hit = intersection (
          output, { patch->x, patch->y, patch->width, patch->height });
      if (!hit)
        return output;
      return hull (output, { source.x + (hit->x - patch->x),
                             source.y + (hit->y - patch->y), hit->width,
                             hit->height });
    }
  if (std::holds_alternative<exposure> (params)
      || std::holds_alternative<color_contrast> (params)
      || std::holds_alternative<seeded_noise> (params)
      || std::holds_alternative<calibration> (params)
      || std::holds_alternative<white_balance> (params)
      || std::holds_alternative<sigmoid_settings> (params))
    return output;
  return frame;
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
