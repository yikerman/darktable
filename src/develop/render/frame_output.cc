/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/frame_output.h"
#include "develop/render/point.h"

#include "dt_hl_frame_rgb_cpu.h"

#include <stdexcept>

namespace dt
{
using profile_type = dt_colorspaces_color_profile_type_t;

static profile_type _linear(const bound_target &target)
{
  switch(target.settings.type)
  {
    case DT_COLORSPACE_SRGB:
    case DT_COLORSPACE_LIN_REC709: return DT_COLORSPACE_LIN_REC709;
    case DT_COLORSPACE_SRGB_TRC_REC2020:
    case DT_COLORSPACE_LIN_REC2020: return DT_COLORSPACE_LIN_REC2020;
    default: throw std::invalid_argument("unsupported frame profile");
  }
}

static std::array<float, 9> _matrix(profile_type source, profile_type destination)
{
  if(source == destination) return {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const auto &to = working_profile(source).to_xyz;
  const auto &from = working_profile(destination).from_xyz;
  std::array<float, 9> m;
  for(int i = 0; i < 3; ++i)
    for(int j = 0; j < 3; ++j)
      m[3*i+j] = to[3*i] * from[j] + to[3*i+1] * from[j+3] + to[3*i+2] * from[j+6];
  return m;
}

static image_buffer _convert(const image_buffer &input, profile_type from, profile_type to,
                             float headroom, bool srgb = false)
{
  const auto m = _matrix(from, to);
  auto output = image_buffer::allocate(input.bounds(), input.format(), input.grid());
  if(dt_hl_frame_rgb_cpu(input.raw(), m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8],
                         headroom, srgb, output.raw()))
    throw std::runtime_error("Halide frame conversion failed");
  return output;
}

render_frame make_frame(const render_request &request, const evaluated_image &image)
{
  if(image.pixels.format().model != color_model::rgb)
    throw std::invalid_argument("frame requires working RGB");

  // linear output can exceed its nominal peak. a proof display clips in
  // its own primaries before conversion to the window's monitor.
  const auto &delivery = request.delivery;
  auto encoding = _linear(delivery);
  const float clip = encoding == delivery.settings.type ? 0.f : 1.f;
  auto pixels = _convert(image.pixels, request.closure.root->working, encoding, clip);
  const auto &display = request.options.display;
  if(display)
  {
    if(display->paper) throw std::invalid_argument("paper simulation requires a printer profile");
    if(const auto &proof = display->proof)
    {
      const auto device = _linear(*proof);
      pixels = _convert(pixels, encoding, device, proof->settings.peak / DT_HDR_REFERENCE_WHITE_NITS);
      encoding = device;
    }
    const auto monitor = _linear(display->monitor);
    if(monitor != encoding) pixels = _convert(pixels, encoding, monitor, 0.f);
    encoding = monitor;
  }
  return {std::move(pixels), delivery, display, encoding};
}

image_buffer encode_frame(const render_frame &frame)
{
  if(frame.target().settings.type == frame.encoding) return frame.pixels;
  return _convert(frame.pixels, frame.encoding, frame.encoding, 1.f, true);
}
}
