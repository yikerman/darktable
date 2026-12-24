/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/support.h"
#include "kernels/blurs_convolve.h"
#include "kernels/clone_patch.h"
#include "kernels/seeded_noise.h"

#include <HalideBuffer.h>
#include <algorithm>
#include <stdexcept>

namespace dt
{
pixel_rect required_input(const settings &params, pixel_rect frame, pixel_rect output, double scale)
{
  if(intersection(frame, output) != output) throw std::invalid_argument("request outside frame");
  if(std::holds_alternative<blur>(params) || std::holds_alternative<operation_values>(params))
  {
    const auto *filter = std::get_if<blur>(&params);
    const std::int64_t r = filter ? filter->radius : support_for(
        std::get<operation_values>(params), {frame.width, frame.height, scale}).radius;
    if(r < 0) return frame;
    if(!r) return output;
    const auto x = std::max<std::int64_t>(frame.x, output.x - r);
    const auto y = std::max<std::int64_t>(frame.y, output.y - r);
    const auto end = std::min<std::int64_t>(frame.x + frame.width, output.x + output.width + r);
    const auto bottom = std::min<std::int64_t>(frame.y + frame.height, output.y + output.height + r);
    return {int(x), int(y), int(end - x), int(bottom - y)};
  }
  if(const auto *patch = std::get_if<clone_patch>(&params))
  {
    const pixel_rect source{patch->source_x, patch->source_y, patch->width, patch->height};
    if(intersection(frame, source) != source) throw std::invalid_argument("clone source outside frame");
    auto hit = intersection(output, {patch->x, patch->y, patch->width, patch->height});
    if(!hit) return output;
    const int sx = source.x + (hit->x - patch->x), sy = source.y + (hit->y - patch->y);
    const int x = std::min(output.x, sx), y = std::min(output.y, sy);
    return {x, y, std::max(output.x + output.width, sx + hit->width) - x,
                  std::max(output.y + output.height, sy + hit->height) - y};
  }
  if(std::holds_alternative<exposure>(params) || std::holds_alternative<color_contrast>(params)
     || std::holds_alternative<seeded_noise>(params) || std::holds_alternative<calibration>(params)
     || std::holds_alternative<white_balance>(params)
     || std::holds_alternative<sigmoid_settings>(params)) return output;
  return frame;
}

static void _check_window(const image_buffer &input, pixel_rect output)
{
  if(input.format().model != color_model::rgb || intersection(input.bounds(), output) != output)
    throw std::invalid_argument("expected an RGB window");
}

image_buffer apply_blur(const image_buffer &input, blur params, pixel_rect output, device_chain *chain)
{
  _check_window(input, output);
  if(params.radius < 1) throw std::invalid_argument("invalid filter radius");
  auto taps = std::make_shared<Halide::Runtime::Buffer<float>>(27);
  int i = 0;
  for(int y = -1; y <= 1; ++y)
    for(int x = -1; x <= 1; ++x)
    {
      (*taps)(i++) = x * params.radius;
      (*taps)(i++) = y * params.radius;
      (*taps)(i++) = (x ? .25f : .5f) * (y ? .25f : .5f);
    }
  return invoke_image(chain, output, input.format(), input.grid(), kernels::blurs_convolve,
                      input, taps);
}

image_buffer apply_clone(const image_buffer &input, clone_patch p, pixel_rect output, device_chain *chain)
{
  _check_window(input, output);
  return invoke_image(chain, output, input.format(), input.grid(), kernels::clone_patch,
                      input, p.x, p.y, p.width, p.height, p.source_x, p.source_y);
}

image_buffer apply_noise(const image_buffer &input, seeded_noise params, pixel_rect output, device_chain *chain)
{
  _check_window(input, output);
  return invoke_image(chain, output, input.format(), input.grid(), kernels::seeded_noise,
                      input, params.seed, params.amplitude);
}
}
