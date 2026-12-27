/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/printprof.hpp"
#include "codecs/icc.h"
#include "codecs/input.h"
#include "codecs/output_tags.h"
#include "dt_hl_print_paper_cpu.h"

namespace dt::printing
{
namespace
{
constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };
constexpr sample_format inks{ color_model::cmyk, channel_role::ink };

image_buffer
_paper (const image_buffer &input, bool composite)
{
  auto result = image_buffer::allocate (input.bounds (), rgba, input.grid ());
  if (dt_hl_print_paper_cpu (input.raw (), composite, result.raw ()))
    throw std::runtime_error ("cannot prepare paper background");
  return result;
}

cmsUInt32Number
_format (sample_format format, precision depth)
{
  const bool ink = format.role == channel_role::ink;
  if (depth == precision::u16)
    return ink ? TYPE_CMYK_16 : TYPE_RGBA_16;
  if (depth == precision::u8)
    return ink ? TYPE_CMYK_8 : TYPE_RGBA_8;
  throw std::invalid_argument ("printing requires 8 or 16 bits per channel");
}

template <typename T>
auto
_convert (const encoded_image &codes, const icc::profile_handle &from,
          const icc::profile_handle &to, sample_format format,
          cmsUInt32Number out, int intent, bool bpc)
{
  auto run = [&] (const auto &input)
    {
      return icc::transform<T> (input, format, from.get (),
                                _format (input.format (), codes.depth),
                                to.get (), out, intent, bpc);
    };
  if (codes.depth == precision::u8)
    return run (std::get<sample_buffer<std::uint8_t>> (codes.pixels));
  return run (std::get<sample_buffer<std::uint16_t>> (codes.pixels));
}
}

void
validate_color (const bound_target &image, const color_settings &settings)
{
  _format (rgba, settings.depth);
  if (dt_colorspaces_hdr_transfer (image.settings.type)
      || image.settings.peak > DT_HDR_REFERENCE_WHITE_NITS)
    throw std::invalid_argument ("printing requires an SDR output profile");
  if (!settings.printer)
    {
      if (image.model != color_model::rgb)
        throw std::invalid_argument (
            "a CMYK delivery needs an explicit printer profile");
      if (settings.paper)
        throw std::invalid_argument (
            "paper simulation requires a printer profile");
      return;
    }
  const auto &printer = *settings.printer;
  if (!printer.profile || printer.settings.peak > DT_HDR_REFERENCE_WHITE_NITS)
    throw std::invalid_argument ("expected an SDR printer ICC profile");
  if (settings.paper
      && cmsGetDeviceClass (icc::open (*printer.profile).get ())
             != cmsSigOutputClass)
    throw std::invalid_argument (
        "paper simulation requires an output profile");
}

bool
printer_exceeds (const bound_target &image, const bound_target &printer)
{
  if (image.model != color_model::rgb || printer.model != color_model::rgb)
    return false;
  constexpr int steps = 9, count = steps * steps * steps;
  auto codes
      = sample_buffer<std::uint16_t>::allocate ({ 0, 0, count, 1 }, rgba);
  for (int i = 0; i < count; ++i)
    {
      const int levels[]{ i % steps, i / steps % steps, i / steps / steps,
                          steps - 1 };
      for (int c = 0; c < 4; ++c)
        codes (i, 0, c) = levels[c] * UINT16_MAX / (steps - 1);
    }
  const auto from = icc::open (output_icc (printer).value ()),
             light = icc::open (linear_icc (DT_COLORSPACE_LIN_REC2020));
  const auto colors = icc::transform<float> (
      codes, rgba, from.get (), TYPE_RGBA_16, light.get (), TYPE_RGBA_FLT,
      INTENT_RELATIVE_COLORIMETRIC, false);
  const auto flags = gamut_flags (colors, DT_COLORSPACE_LIN_REC2020, image);
  int outside = 0;
  for (int i = 0; i < count; ++i)
    outside += flags (i, 0, 0) != std::uint8_t (gamut_flag::inside);
  return outside > count / 20;
}

encoded_image
print_pixels (const render_request &request, const evaluated_image &image,
              const color_settings &settings)
{
  validate_color (request.delivery, settings);
  if (request.options.depth != settings.depth
      || image.pixels.format () != rgba)
    throw std::invalid_argument ("invalid print samples");
  evaluated_image paper{ _paper (image.pixels, true), {} };
  paper.output = image.output;
  auto codes = deliver_pixels (request, paper);
  if (!settings.printer
      || codes.icc->id () == settings.printer->profile->id ())
    return codes;

  const auto &printer = *settings.printer;
  const auto &p = printer.settings;
  const auto from = icc::open (*codes.icc);
  const auto to = icc::open (*printer.profile);
  const auto format = printer.model == color_model::cmyk ? inks : rgba;
  const auto out = _format (format, settings.depth);
  if (settings.depth == precision::u8)
    codes.pixels = _convert<std::uint8_t> (codes, from, to, format, out,
                                           p.intent, p.bpc);
  else
    codes.pixels = _convert<std::uint16_t> (codes, from, to, format, out,
                                            p.intent, p.bpc);
  codes.icc = printer.profile;
  codes.intent = p.intent;
  codes.cicp.reset ();
  codes.linear_rgb = printer.linear_rgb;
  return codes;
}

render_frame
print_proof (const render_request &request, const encoded_image &codes,
             const color_settings &settings, const bound_target &monitor)
{
  const auto &device = settings.printer.value_or (request.delivery);
  if (!codes.icc || codes.icc->id () != output_icc (device).value ().id ()
      || codes.depth != settings.depth || monitor.model != color_model::rgb)
    throw std::invalid_argument ("proof and print delivery disagree");

  // return from the actual quantized channels. paper simulation changes
  // only this direction and never the bytes sent to the printer
  const auto working = request.closure.root->working;
  const auto from = icc::open (*codes.icc);
  const auto light = icc::open (linear_icc (working));
  const auto seen
      = _convert<float> (codes, from, light, rgba, TYPE_RGBA_FLT,
                         settings.paper ? INTENT_ABSOLUTE_COLORIMETRIC
                                        : INTENT_RELATIVE_COLORIMETRIC,
                         !settings.paper);
  auto view = request;
  view.delivery = bind_target ({ working, "", DT_INTENT_RELATIVE_COLORIMETRIC,
                                 0, DT_HDR_REFERENCE_WHITE_NITS });
  view.options.display = display_targets{ monitor, {} };
  auto frame = make_frame (view, { _paper (seen, false), {} });
  frame.delivery = request.delivery;
  frame.display = display_targets{ monitor, settings.printer, settings.paper };
  return frame;
}
}
