/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/icc.h"
#include "codecs/input.h"
#include "codecs/output_tags.h"
#include "runtime/delivery.h"
#include "runtime/device.h"
#include "runtime/point.h"

#include "dt_hl_frame_rgb_cpu.h"
#include "dt_hl_gamut_flags_cpu.h"
#include "dt_hl_hdr_to_hdr_cpu.h"
#include "dt_hl_ink_fraction_cpu.h"
#include "dt_hl_mask_display_cpu.h"
#include "dt_hl_mask_range_cpu.h"
#include "dt_hl_pack_u16_cpu.h"
#include "dt_hl_restore_alpha_cpu.h"

#include <lcms2.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
using profile_type = dt_colorspaces_color_profile_type_t;

static profile_type
_linear (const bound_target &target)
{
  switch (target.settings.type)
    {
    case DT_COLORSPACE_SRGB:
    case DT_COLORSPACE_LIN_REC709:
      return DT_COLORSPACE_LIN_REC709;
    case DT_COLORSPACE_PQ_REC2020:
    case DT_COLORSPACE_HLG_REC2020:
    case DT_COLORSPACE_SRGB_TRC_REC2020:
    case DT_COLORSPACE_LIN_REC2020:
      return DT_COLORSPACE_LIN_REC2020;
    case DT_COLORSPACE_PQ_P3:
    case DT_COLORSPACE_HLG_P3:
    case DT_COLORSPACE_DISPLAY_P3:
      return DT_COLORSPACE_DISPLAY_P3;
    default:
      return DT_COLORSPACE_NONE;
    }
}

static const working_matrices &
_primaries (profile_type type)
{
  if (type != DT_COLORSPACE_DISPLAY_P3)
    return working_profile (type);
  // LittleCMS D50 colorants and inverse from common/colorspaces.c:84-88,
  // before ICC quantization
  static constexpr working_matrices p3{
    { .5151158052f, .2411875877f, -.0010501055f, .2919851691f, .6922499407f,
      .0418803932f, .1570990403f, .0665624639f, .7840697333f },
    { 2.4040071964f, -.8422180414f, .0482060239f, -.9899332523f, 1.7988349199f,
      -.0974090025f, -.3976365924f, .0160403661f, 1.2740074396f }
  };
  return p3;
}

static std::array<float, 9>
_matrix (profile_type source, profile_type destination)
{
  if (source == destination)
    return { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  return matrix_between (_primaries (source), _primaries (destination));
}

static image_buffer
_convert (const image_buffer &input, profile_type from, profile_type to,
          float headroom = 0, bool srgb = false)
{
  const auto m = _matrix (from, to);
  auto output = image_buffer::allocate (input.bounds (), input.format (),
                                        input.grid ());
  if (dt_hl_frame_rgb_cpu (input.raw (), m[0], m[1], m[2], m[3], m[4], m[5],
                           m[6], m[7], m[8], headroom, srgb, output.raw ()))
    throw std::runtime_error ("Halide frame conversion failed");
  return output;
}

static image_buffer
_hdr (const image_buffer &input, int from, int to)
{
  auto result = image_buffer::allocate (input.bounds (), input.format (),
                                        input.grid ());
  if (dt_hl_hdr_to_hdr_cpu (input.raw (), 1, 0, 0, 0, 1, 0, 0, 0, 1, from, to,
                            result.raw ()))
    throw std::runtime_error ("HDR transfer failed");
  return result;
}

static constexpr sample_format _inks{ color_model::cmyk, channel_role::ink };

static image_buffer
_encode (const image_buffer &input, profile_type encoding,
         const bound_target &target)
{
  if (_linear (target) != DT_COLORSPACE_NONE)
    {
      const auto transfer = dt_colorspaces_hdr_transfer (target.settings.type);
      if (transfer)
        return _hdr (input, DT_HDR_NONE, transfer);
      if (target.linear_rgb)
        return input;
      return _convert (input, encoding, encoding, 1.f, true);
    }

  const auto source = icc::open (linear_icc (encoding));
  const auto profile = icc::open (output_icc (target).value ());
  const auto &t = target.settings;
  if (target.model == color_model::rgb)
    {
      auto encoded = icc::transform<float> (
          input, input.format (), source.get (), TYPE_RGBA_FLT, profile.get (),
          TYPE_RGBA_FLT, t.intent, t.bpc);
      return target.linear_rgb ? encoded
                               : _convert (encoded, encoding, encoding, 1.f);
    }

  const auto percentages
      = icc::transform<float> (input, _inks, source.get (), TYPE_RGBA_FLT,
                               profile.get (), TYPE_CMYK_FLT, t.intent, t.bpc);
  auto ink = image_buffer::allocate (input.bounds (), _inks, input.grid ());
  if (dt_hl_ink_fraction_cpu (percentages.raw (), ink.raw ()))
    throw std::runtime_error ("invalid ink conversion");
  return ink;
}

static void
_linearize (cmsHPROFILE profile)
{
  std::unique_ptr<cmsToneCurve, decltype (&cmsFreeToneCurve)> identity (
      cmsBuildGamma (nullptr, 1), cmsFreeToneCurve);
  for (const auto tag :
       { cmsSigRedTRCTag, cmsSigGreenTRCTag, cmsSigBlueTRCTag })
    if (!identity || !cmsWriteTag (profile, tag, identity.get ()))
      throw std::invalid_argument ("cannot linearize display profile");
}

static unsigned
_format (const bound_target &target)
{
  return target.model == color_model::cmyk ? TYPE_CMYK_16 : TYPE_RGBA_16;
}

static sample_buffer<std::uint16_t>
_separate (const image_buffer &input, cmsHPROFILE linear,
           const bound_target &target, cmsHPROFILE profile)
{
  return icc::transform<std::uint16_t> (
      input, target.model == color_model::cmyk ? _inks : input.format (),
      linear, TYPE_RGBA_FLT, profile, _format (target), target.settings.intent,
      target.settings.bpc);
}

// the device consumes bounded delivery codes, including already separated ink,
// before a return to light (common/color_output.c:395-412,476-486)
static sample_buffer<std::uint16_t>
_to_device (const image_buffer &input, cmsHPROFILE linear,
            const bound_target &delivery, const bound_target &target,
            cmsHPROFILE device)
{
  const auto space = _linear (delivery);
  const auto transfer = dt_colorspaces_hdr_transfer (delivery.settings.type);
  const auto source = icc::open (transfer ? builtin_icc (space)
                                          : output_icc (delivery).value ());
  if (transfer && space == DT_COLORSPACE_DISPLAY_P3)
    _linearize (source.get ());
  const auto codes = [&]
    {
      if (space == DT_COLORSPACE_NONE)
        return _separate (input, linear, delivery, source.get ());
      const auto channels
          = transfer ? input : _encode (input, space, delivery);
      auto words = sample_buffer<std::uint16_t>::allocate (
          input.bounds (), input.format (), input.grid ());
      if (dt_hl_pack_u16_cpu (channels.raw (), 0, 0, 65535, words.raw ()))
        throw std::runtime_error ("quantization failed");
      return words;
    }();
  return icc::transform<std::uint16_t> (
      codes, target.model == color_model::cmyk ? _inks : input.format (),
      source.get (), _format (delivery), device, _format (target),
      target.settings.intent, target.settings.bpc);
}

// a device has four ink channels or three RGB channels. the photographic
// alpha is restored separately after the return through the profile.
static image_buffer
_proof (const image_buffer &input, const bound_target &target, bool paper,
        bool simulated_display, const bound_target *delivery = nullptr)
{
  const auto device = icc::open (output_icc (target).value ());
  const auto linear = icc::open (linear_icc (DT_COLORSPACE_LIN_REC2020));
  if (paper && target.device != device_kind::printer)
    throw std::invalid_argument (
        "paper simulation requires an output profile");
  const auto &t = target.settings;
  if (target.device == device_kind::matrix_display
      && (target.linear_rgb || simulated_display))
    {
      if (!target.linear_rgb)
        {
          _linearize (device.get ());
        }
      auto light = icc::transform<float> (
          input, input.format (), linear.get (), TYPE_RGBA_FLT, device.get (),
          TYPE_RGBA_FLT, t.intent, t.bpc);
      if (simulated_display)
        light = _convert (light, DT_COLORSPACE_LIN_REC2020,
                          DT_COLORSPACE_LIN_REC2020,
                          t.peak / DT_HDR_REFERENCE_WHITE_NITS);
      return icc::transform<float> (
          light, input.format (), device.get (), TYPE_RGBA_FLT, linear.get (),
          TYPE_RGBA_FLT, INTENT_RELATIVE_COLORIMETRIC, false);
    }
  const auto format = _format (target);
  const auto sent
      = delivery ? _to_device (input, linear.get (), *delivery, target,
                               device.get ())
                 : _separate (input, linear.get (), target, device.get ());
  auto seen = icc::transform<float> (sent, input.format (), device.get (),
                                     format, linear.get (), TYPE_RGBA_FLT,
                                     paper ? INTENT_ABSOLUTE_COLORIMETRIC
                                           : INTENT_RELATIVE_COLORIMETRIC,
                                     !paper);
  auto result = image_buffer::allocate (input.bounds (), input.format (),
                                        input.grid ());
  if (dt_hl_restore_alpha_cpu (seen.raw (), input.raw (), result.raw ()))
    throw std::runtime_error ("cannot restore alpha after proof");
  return result;
}

render_frame
make_frame (const render_request &request, const evaluated_image &image)
{
  if (image.pixels.format ().model != color_model::rgb)
    throw std::invalid_argument ("frame requires working RGB");
  const auto &delivery = request.delivery;
  const auto &display = request.options.display;
  auto encoding = request.closure.root->working;
  auto pixels = image.pixels;
  auto convert = [&] (profile_type destination, float clip = 0)
    {
      pixels = _convert (pixels, encoding, destination, clip);
      encoding = destination;
    };

  const bool same_medium
      = display && display->proof && delivery.profile
        && display->proof->profile
        && display->proof->profile->id () == delivery.profile->id ();
  const bool convert_device
      = display && display->proof && !same_medium
        && display->proof->device != device_kind::matrix_display;
  const auto linear = _linear (delivery);
  const auto transfer = dt_colorspaces_hdr_transfer (delivery.settings.type);
  if (linear != DT_COLORSPACE_NONE)
    {
      convert (linear, transfer || delivery.linear_rgb ? 0.f : 1.f);
      if (display && transfer)
        pixels = _hdr (_hdr (pixels, DT_HDR_NONE, transfer), transfer,
                       DT_HDR_NONE);
    }
  else
    {
      // use the same wide intermediate for separation on screen and on disk
      convert (delivery.model == color_model::cmyk || display
                   ? DT_COLORSPACE_LIN_REC2020
                   : encoding);
      if (display && !convert_device)
        {
          // a shared medium needs just one separation. a linear image still
          // has its full range until the simulated display limits it
          const bool shared_light = same_medium && delivery.linear_rgb;
          pixels = _proof (pixels, shared_light ? *display->proof : delivery,
                           display->paper && (!display->proof || same_medium),
                           shared_light);
        }
    }

  std::optional<image_buffer> monitor_codes;
  if (display)
    {
      if (convert_device)
        {
          pixels = _proof (pixels, *display->proof, display->paper, true,
                           &delivery);
          encoding = DT_COLORSPACE_LIN_REC2020;
        }
      else if (const auto &proof = display->proof; proof && !same_medium)
        {
          const auto device = _linear (*proof);
          if (device == DT_COLORSPACE_NONE)
            {
              if (encoding != DT_COLORSPACE_LIN_REC2020)
                convert (DT_COLORSPACE_LIN_REC2020);
              pixels = _proof (pixels, *proof, display->paper, true);
            }
          else
            {
              if (display->paper)
                throw std::invalid_argument (
                    "paper simulation requires an output profile");
              convert (device,
                       proof->settings.peak / DT_HDR_REFERENCE_WHITE_NITS);
            }
        }
      else if (display->paper && linear != DT_COLORSPACE_NONE)
        throw std::invalid_argument (
            "paper simulation requires an output profile");

      const auto monitor = _linear (display->monitor);
      if (monitor == DT_COLORSPACE_NONE)
        {
          if (encoding != DT_COLORSPACE_LIN_REC2020)
            convert (DT_COLORSPACE_LIN_REC2020);
          monitor_codes = _encode (pixels, encoding, display->monitor);
          const auto profile
              = icc::open (output_icc (display->monitor).value ());
          const auto light = icc::open (linear_icc (encoding));
          pixels = icc::transform<float> (*monitor_codes, pixels.format (),
                                          profile.get (), TYPE_RGBA_FLT,
                                          light.get (), TYPE_RGBA_FLT,
                                          INTENT_RELATIVE_COLORIMETRIC, false);
        }
      else
        {
          if (monitor != encoding)
            convert (monitor);
          if (monitor == DT_COLORSPACE_DISPLAY_P3)
            {
              monitor_codes = _encode (pixels, monitor, display->monitor);
              convert (DT_COLORSPACE_LIN_REC2020);
            }
        }
    }
  const auto &options = request.options;
  const bool overlay = options.show_mask && image.plane;
  if (overlay || image.channel)
    {
      const auto &monitor = display->monitor;
      const auto codes = monitor_codes ? *monitor_codes
                                       : _encode (pixels, encoding, monitor);
      const auto &plane = overlay ? *image.plane : *image.channel;
      const auto &probe = image.channel ? *image.channel : plane;
      auto painted = image_buffer::allocate (codes.bounds (), codes.format (),
                                             codes.grid ());
      if (dt_hl_mask_display_cpu (
              codes.raw (), plane.raw (), probe.raw (), int (overlay),
              image.channel ? int (options.channel->component) : -1,
              int (options.false_color), options.mask_mix, painted.raw ()))
        throw std::runtime_error ("mask display failed");
      monitor_codes = painted;
      if (const auto transfer
          = dt_colorspaces_hdr_transfer (monitor.settings.type))
        pixels = _convert (_hdr (painted, transfer, DT_HDR_NONE),
                           _linear (monitor), encoding);
      else
        {
          const auto profile = icc::open (output_icc (monitor).value ());
          const auto light = icc::open (linear_icc (encoding));
          pixels = icc::transform<float> (painted, painted.format (),
                                          profile.get (), TYPE_RGBA_FLT,
                                          light.get (), TYPE_RGBA_FLT,
                                          INTENT_RELATIVE_COLORIMETRIC, false);
        }
    }
  return {
    std::move (pixels),        delivery,           display,       encoding,
    std::move (monitor_codes), image.observations, image.channel, overlay
  };
}

mask_band
pick_band (const image_buffer &channel, mask_channel component,
           pixel_rect region)
{
  auto sample = channel.crop (region);
  Halide::Runtime::Buffer<float, 1> range (4);
  if (dt_hl_mask_range_cpu (sample.raw (), range.raw_buffer ()))
    throw std::runtime_error ("mask range failed");
  const bool hue = component == mask_channel::hue
                   || component == mask_channel::hz
                   || component == mask_channel::lab_hue;
  const bool wrap = hue && range (3) - range (2) < range (1) - range (0)
                    && range (2) < .5f && range (3) > .5f;
  const float low = wrap ? range (3) - .5f : range (0);
  const float high = wrap ? range (2) + .5f : range (1);
  const bool signed_lab
      = component == mask_channel::lab_a || component == mask_channel::lab_b;
  const bool jz
      = component == mask_channel::jz || component == mask_channel::cz;
  const float span = jz ? .01f : 1.f;
  const float edge = span * .01f;
  const float inner = high - low < 2 * edge ? 0 : edge;
  mask_band band{ { low - edge, low + inner, high - inner, high + edge },
                  true,
                  wrap };
  const float start = signed_lab ? -.5f : 0.f;
  for (auto &limit : band.limits)
    limit = std::clamp (limit, start, start + span);
  return band;
}

image_buffer
encode_frame (const render_frame &frame)
{
  if (frame.monitor_codes)
    return *frame.monitor_codes;
  return _encode (frame.pixels, frame.encoding, frame.target ());
}

sample_buffer<std::uint8_t>
gamut_flags (const image_buffer &input, profile_type working,
             const bound_target &target, float lower, float upper)
{
  if (input.format ().model != color_model::rgb
      || !(lower >= 0 && upper <= 1 && lower < upper))
    throw std::invalid_argument ("invalid gamut check");
  const auto space = _linear (target);
  const auto transfer = dt_colorspaces_hdr_transfer (target.settings.type);
  auto wanted
      = space == DT_COLORSPACE_NONE
            ? on_host ([&] (device_chain &chain)
                         { return rgb_to_lab (chain, input, working); })
            : _convert (input, working, space);
  auto made = wanted;
  constexpr float tolerance = 8.f / 65536;
  float high = (transfer == DT_HDR_PQ ? DT_HDR_PQ_PEAK_SCALE : 1.f)
               * (upper == 1 ? 1.f + tolerance : upper);
  if (space == DT_COLORSPACE_NONE)
    {
      const auto profile = icc::open (output_icc (target).value ());
      const icc::profile_handle lab (cmsCreateLab4Profile (nullptr),
                                     cmsCloseProfile);
      if (!lab)
        throw std::runtime_error ("cannot create Lab profile");
      const bool ink = target.model == color_model::cmyk;
      const auto format = ink ? TYPE_CMYK_16 : TYPE_RGBA_16;
      const auto codes = icc::transform<std::uint16_t> (
          wanted, ink ? _inks : input.format (), lab.get (), TYPE_LabA_FLT,
          profile.get (), format, INTENT_RELATIVE_COLORIMETRIC, false);
      made = icc::transform<float> (codes, wanted.format (), profile.get (),
                                    format, lab.get (), TYPE_LabA_FLT,
                                    INTENT_RELATIVE_COLORIMETRIC, false);
      const auto lightness = [] (float y)
        {
          const cmsCIEXYZ xyz{ 0, y, 0 };
          cmsCIELab value;
          cmsXYZ2Lab (cmsD50_XYZ (), &value, &xyz);
          return float (value.L);
        };
      lower = lightness (lower);
      high = lightness (upper == 1 ? 1.001f : upper);
    }
  auto flags = sample_buffer<std::uint8_t>::allocate (
      input.bounds (), { color_model::none, channel_role::gamut },
      input.grid ());
  if (dt_hl_gamut_flags_cpu (wanted.raw (), made.raw (),
                             space == DT_COLORSPACE_NONE, transfer, lower,
                             high, tolerance, 1e-6f, flags.raw ()))
    throw std::runtime_error ("gamut check failed");
  return flags;
}
}
