/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/delivery.h"
#include "imageio/input.h"
#include "dt_hl_pack_u8_cpu.h"
#include "dt_hl_pack_u16_cpu.h"
#include "dt_hl_sigmoid_ratio_cpu.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
sigmoid_curve prepare_sigmoid(const bound_target &target, sigmoid_settings s)
{
  constexpr double grey = .1845;
  if(!(s.contrast >= .1f && s.contrast <= 10 && s.skew >= -1 && s.skew <= 1
       && s.white >= .2f && s.white <= 16 && s.black >= 0 && s.black <= .15f))
    throw std::invalid_argument("invalid sigmoid settings");

  // for a zero-fog sigmoid the derivative at grey is
  // film * paper * (1 - (grey / white)^(1 / paper)). hold that slope fixed.
  const double white = std::min(16.f, s.white * (target.settings.peak / DT_HDR_REFERENCE_WHITE_NITS));
  const double paper = std::pow(5., -s.skew);
  const double relation = std::expm1(std::log(white / grey) / paper);
  const double film = s.contrast * (1 - grey) * (1 + relation) / (paper * relation);
  const double fog = s.black == 0 ? 0
      : grey / std::expm1(std::log(std::expm1(std::log(white / s.black) / paper) / relation) / film);
  return {float(white), float(relation), float(fog), float(film), float(paper), s.black};
}

image_buffer apply_sigmoid_ratio(const image_buffer &input, const bound_target &target, sigmoid_settings s)
{
  if(input.format().model != color_model::rgb) throw std::invalid_argument("sigmoid requires linear RGB");
  const auto curve = prepare_sigmoid(target, s);
  auto result = image_buffer::allocate(input.bounds(), input.format(), input.grid());
  if(dt_hl_sigmoid_ratio_cpu(input.raw(), curve.white, curve.relation, curve.fog,
                              curve.film_power, curve.paper_power, curve.black, result.raw()))
    throw std::runtime_error("sigmoid failed");
  return result;
}

std::optional<cicp_tags> output_cicp(const bound_target &target)
{
  switch(target.settings.type)
  {
    case DT_COLORSPACE_LIN_REC709: return cicp_tags{1, 8};
    case DT_COLORSPACE_LIN_REC2020: return cicp_tags{9, 8};
    case DT_COLORSPACE_SRGB: return cicp_tags{1, 13};
    case DT_COLORSPACE_REC709: return cicp_tags{1, 1};
    case DT_COLORSPACE_DISPLAY_P3: return cicp_tags{12, 13};
    case DT_COLORSPACE_SRGB_TRC_REC2020: return cicp_tags{9, 13};
    case DT_COLORSPACE_PQ_REC2020: return cicp_tags{9, 16};
    case DT_COLORSPACE_HLG_REC2020: return cicp_tags{9, 18};
    case DT_COLORSPACE_PQ_P3: return cicp_tags{12, 16};
    case DT_COLORSPACE_HLG_P3: return cicp_tags{12, 18};
    default: return {};
  }
}

std::optional<pinned_asset> output_icc(const bound_target &target)
{
  if(target.profile) return target.profile;
  const auto type = target.settings.type;
  if(dt_colorspaces_hdr_transfer(type)) return {};
  return builtin_icc(type);
}

template<typename T>
static sample_buffer<T> _pack(const image_buffer &image, const render_options &options, auto kernel)
{
  auto packed = sample_buffer<T>::allocate(image.bounds(), image.format(), image.grid());
  const bool ink = image.format().role == channel_role::ink;
  const int maximum = (1 << sample_bits(options.depth)) - 1;
  if(kernel(image.raw(), options.dithering == dither::automatic, ink, maximum, packed.raw()))
    throw std::runtime_error("quantization failed");
  return packed;
}

encoded_image deliver_pixels(const render_request &request, const evaluated_image &image)
{
  const auto &options = request.options;
  if(options.display || request.delivery.model != options.format.model)
    throw std::invalid_argument("delivery and requested encoding disagree");
  if(options.format.role == channel_role::ink
     && options.depth != precision::u8 && options.depth != precision::u16)
    throw std::invalid_argument("ink output requires 8 or 16 bits");

  const auto channels = encode_frame(make_frame(request, image));
  if(channels.format() != options.format) throw std::invalid_argument("unexpected delivery channels");
  const auto icc = output_icc(request.delivery);
  const auto cicp = output_cicp(request.delivery);
  coded_pixels pixels = channels;
  if(options.depth == precision::u8)
    pixels = _pack<std::uint8_t>(channels, options, dt_hl_pack_u8_cpu);
  else if(!floating_point(options.depth))
    pixels = _pack<std::uint16_t>(channels, options, dt_hl_pack_u16_cpu);
  return {std::move(pixels), icc, cicp, options.depth, request.delivery.settings.intent, request.delivery.linear_rgb};
}
}
