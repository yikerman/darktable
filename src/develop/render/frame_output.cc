/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "develop/render/delivery.h"
#include "develop/render/point.h"
#include "imageio/input.h"

#include "dt_hl_frame_rgb_cpu.h"
#include "dt_hl_gamut_flags_cpu.h"
#include "dt_hl_hdr_to_hdr_cpu.h"
#include "dt_hl_ink_fraction_cpu.h"
#include "dt_hl_restore_alpha_cpu.h"

#include <lcms2.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dt
{
using profile_type = dt_colorspaces_color_profile_type_t;
using profile_handle = std::unique_ptr<void, decltype(&cmsCloseProfile)>;

static profile_handle _open(const pinned_asset &profile)
{
  const auto bytes = profile.bytes();
  profile_handle result(cmsOpenProfileFromMem(bytes.data(), bytes.size()), cmsCloseProfile);
  if(!result) throw std::invalid_argument("invalid ICC profile");
  return result;
}

template<typename Out, typename In>
static sample_buffer<Out> _icc(const sample_buffer<In> &input, sample_format format,
                               cmsHPROFILE from, cmsUInt32Number in, cmsHPROFILE to,
                               cmsUInt32Number out, int intent, bool bpc)
{
  // the abstract Lab endpoint is the PCS itself, with no device intent tables
  if((in != TYPE_LabA_FLT && !cmsIsIntentSupported(from, intent, LCMS_USED_AS_INPUT))
     || (out != TYPE_LabA_FLT && !cmsIsIntentSupported(to, intent, LCMS_USED_AS_OUTPUT)))
    throw std::invalid_argument("unsupported ICC direction or rendering intent");
  const auto flags = cmsFLAGS_NOCACHE | (bpc ? cmsFLAGS_BLACKPOINTCOMPENSATION : 0)
                     | (T_EXTRA(in) && T_EXTRA(out) ? cmsFLAGS_COPY_ALPHA : 0);
  std::unique_ptr<void, decltype(&cmsDeleteTransform)> transform(
      cmsCreateTransform(from, in, to, out, intent, flags), cmsDeleteTransform);
  if(!transform) throw std::invalid_argument("unsupported ICC transform");
  const auto r = input.bounds();
  auto result = sample_buffer<Out>::allocate(r, format, input.grid());
  cmsDoTransformLineStride(transform.get(), &input(r.x, r.y), result.raw()->host, r.width, r.height,
                           input.row_stride() * sizeof(In), result.row_stride() * sizeof(Out), 0, 0);
  result.raw()->set_host_dirty();
  return result;
}

static profile_type _linear(const bound_target &target)
{
  switch(target.settings.type)
  {
    case DT_COLORSPACE_SRGB:
    case DT_COLORSPACE_LIN_REC709: return DT_COLORSPACE_LIN_REC709;
    case DT_COLORSPACE_PQ_REC2020:
    case DT_COLORSPACE_HLG_REC2020:
    case DT_COLORSPACE_SRGB_TRC_REC2020:
    case DT_COLORSPACE_LIN_REC2020: return DT_COLORSPACE_LIN_REC2020;
    case DT_COLORSPACE_PQ_P3:
    case DT_COLORSPACE_HLG_P3:
    case DT_COLORSPACE_DISPLAY_P3: return DT_COLORSPACE_DISPLAY_P3;
    default: return DT_COLORSPACE_NONE;
  }
}

static const working_matrices &_primaries(profile_type type)
{
  if(type != DT_COLORSPACE_DISPLAY_P3) return working_profile(type);
  // LittleCMS D50 colorants and inverse from common/colorspaces.c:84-88, before ICC quantization
  static constexpr working_matrices p3{
    { .5151158052f, .2411875877f, -.0010501055f,
      .2919851691f, .6922499407f,  .0418803932f,
      .1570990403f, .0665624639f,  .7840697333f },
    { 2.4040071964f, -.8422180414f,  .0482060239f,
      -.9899332523f, 1.7988349199f, -.0974090025f,
      -.3976365924f,  .0160403661f, 1.2740074396f }
  };
  return p3;
}

static std::array<float, 9> _matrix(profile_type source, profile_type destination)
{
  if(source == destination) return {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const auto &to = _primaries(source).to_xyz;
  const auto &from = _primaries(destination).from_xyz;
  std::array<float, 9> m;
  for(int i = 0; i < 3; ++i)
    for(int j = 0; j < 3; ++j)
      m[3*i+j] = to[3*i] * from[j] + to[3*i+1] * from[j+3] + to[3*i+2] * from[j+6];
  return m;
}

static image_buffer _convert(const image_buffer &input, profile_type from, profile_type to,
                             float headroom = 0, bool srgb = false)
{
  const auto m = _matrix(from, to);
  auto output = image_buffer::allocate(input.bounds(), input.format(), input.grid());
  if(dt_hl_frame_rgb_cpu(input.raw(), m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8],
                         headroom, srgb, output.raw()))
    throw std::runtime_error("Halide frame conversion failed");
  return output;
}

static image_buffer _hdr(const image_buffer &input, int from, int to)
{
  auto result = image_buffer::allocate(input.bounds(), input.format(), input.grid());
  if(dt_hl_hdr_to_hdr_cpu(input.raw(), 1, 0, 0, 0, 1, 0, 0, 0, 1, from, to, result.raw()))
    throw std::runtime_error("HDR transfer failed");
  return result;
}

static constexpr sample_format _inks{color_model::cmyk, channel_role::ink};

static image_buffer _encode(const image_buffer &input, profile_type encoding, const bound_target &target)
{
  if(_linear(target) != DT_COLORSPACE_NONE)
  {
    const auto transfer = dt_colorspaces_hdr_transfer(target.settings.type);
    if(transfer) return _hdr(input, DT_HDR_NONE, transfer);
    if(target.linear_rgb) return input;
    return _convert(input, encoding, encoding, 1.f, true);
  }

  const auto source = _open(linear_icc(encoding));
  const auto profile = _open(output_icc(target).value());
  const auto &t = target.settings;
  if(target.model == color_model::rgb)
  {
    auto encoded = _icc<float>(input, input.format(), source.get(), TYPE_RGBA_FLT, profile.get(),
                                TYPE_RGBA_FLT, t.intent, t.bpc);
    return target.linear_rgb ? encoded : _convert(encoded, encoding, encoding, 1.f);
  }

  const auto percentages = _icc<float>(input, _inks, source.get(), TYPE_RGBA_FLT, profile.get(),
                                        TYPE_CMYK_FLT, t.intent, t.bpc);
  auto ink = image_buffer::allocate(input.bounds(), _inks, input.grid());
  if(dt_hl_ink_fraction_cpu(percentages.raw(), ink.raw()))
    throw std::runtime_error("invalid ink conversion");
  return ink;
}

// a device has four ink channels or three RGB channels. the photographic
// alpha is restored separately after the return through the profile.
static image_buffer _proof(const image_buffer &input, const bound_target &target, bool paper,
                           bool simulated_display)
{
  const auto device = _open(output_icc(target).value());
  const auto linear = _open(linear_icc(DT_COLORSPACE_LIN_REC2020));
  if(paper && cmsGetDeviceClass(device.get()) != cmsSigOutputClass)
    throw std::invalid_argument("paper simulation requires an output profile");
  const auto &t = target.settings;
  if(target.linear_rgb && cmsGetDeviceClass(device.get()) != cmsSigOutputClass)
  {
    auto light = _icc<float>(input, input.format(), linear.get(), TYPE_RGBA_FLT,
                             device.get(), TYPE_RGBA_FLT, t.intent, t.bpc);
    if(simulated_display)
      light = _convert(light, DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_LIN_REC2020,
                       t.peak / DT_HDR_REFERENCE_WHITE_NITS);
    return _icc<float>(light, input.format(), device.get(), TYPE_RGBA_FLT, linear.get(), TYPE_RGBA_FLT,
                       INTENT_RELATIVE_COLORIMETRIC, false);
  }
  const bool inks = target.model == color_model::cmyk;
  const auto format = inks ? TYPE_CMYK_16 : TYPE_RGBA_16;
  auto sent = _icc<std::uint16_t>(input, inks ? _inks : input.format(), linear.get(), TYPE_RGBA_FLT,
                                   device.get(), format, t.intent, t.bpc);
  auto seen = _icc<float>(sent, input.format(), device.get(), format, linear.get(), TYPE_RGBA_FLT,
                           paper ? INTENT_ABSOLUTE_COLORIMETRIC : INTENT_RELATIVE_COLORIMETRIC, !paper);
  auto result = image_buffer::allocate(input.bounds(), input.format(), input.grid());
  if(dt_hl_restore_alpha_cpu(seen.raw(), input.raw(), result.raw()))
    throw std::runtime_error("cannot restore alpha after proof");
  return result;
}

render_frame make_frame(const render_request &request, const evaluated_image &image)
{
  if(image.pixels.format().model != color_model::rgb)
    throw std::invalid_argument("frame requires working RGB");
  const auto &delivery = request.delivery;
  const auto &display = request.options.display;
  auto encoding = request.closure.root->working;
  auto pixels = image.pixels;
  auto convert = [&](profile_type destination, float clip = 0) {
    pixels = _convert(pixels, encoding, destination, clip);
    encoding = destination;
  };

  const bool same_medium = display && display->proof && delivery.profile && display->proof->profile
                           && display->proof->profile->id() == delivery.profile->id();
  const auto linear = _linear(delivery);
  const auto transfer = dt_colorspaces_hdr_transfer(delivery.settings.type);
  if(linear != DT_COLORSPACE_NONE)
  {
    convert(linear, transfer || delivery.linear_rgb ? 0.f : 1.f);
    if(display && transfer)
      pixels = _hdr(_hdr(pixels, DT_HDR_NONE, transfer), transfer, DT_HDR_NONE);
  }
  else
  {
    // use the same wide intermediate for separation on screen and on disk
    convert(delivery.model == color_model::cmyk || display ? DT_COLORSPACE_LIN_REC2020 : encoding);
    if(display) pixels = _proof(pixels, delivery, display->paper && (!display->proof || same_medium), same_medium);
  }

  std::optional<image_buffer> monitor_codes;
  if(display)
  {
    if(const auto &proof = display->proof; proof && !same_medium)
    {
      const auto device = _linear(*proof);
      if(device == DT_COLORSPACE_NONE)
      {
        if(encoding != DT_COLORSPACE_LIN_REC2020) convert(DT_COLORSPACE_LIN_REC2020);
        pixels = _proof(pixels, *proof, display->paper, true);
      }
      else
      {
        if(display->paper) throw std::invalid_argument("paper simulation requires an output profile");
        convert(device, proof->settings.peak / DT_HDR_REFERENCE_WHITE_NITS);
      }
    }
    else if(display->paper && linear != DT_COLORSPACE_NONE)
      throw std::invalid_argument("paper simulation requires an output profile");

    const auto monitor = _linear(display->monitor);
    if(monitor == DT_COLORSPACE_NONE)
    {
      if(encoding != DT_COLORSPACE_LIN_REC2020) convert(DT_COLORSPACE_LIN_REC2020);
      monitor_codes = _encode(pixels, encoding, display->monitor);
      const auto profile = _open(output_icc(display->monitor).value());
      const auto light = _open(linear_icc(encoding));
      pixels = _icc<float>(*monitor_codes, pixels.format(), profile.get(), TYPE_RGBA_FLT,
                           light.get(), TYPE_RGBA_FLT, INTENT_RELATIVE_COLORIMETRIC, false);
    }
    else
    {
      if(monitor != encoding) convert(monitor);
      if(monitor == DT_COLORSPACE_DISPLAY_P3)
      {
        monitor_codes = _encode(pixels, monitor, display->monitor);
        convert(DT_COLORSPACE_LIN_REC2020);
      }
    }
  }
  return {std::move(pixels), delivery, display, encoding, std::move(monitor_codes), image.observations};
}

image_buffer encode_frame(const render_frame &frame)
{
  if(frame.monitor_codes) return *frame.monitor_codes;
  return _encode(frame.pixels, frame.encoding, frame.target());
}

sample_buffer<std::uint8_t> gamut_flags(const image_buffer &input, profile_type working,
                                        const bound_target &target, float lower, float upper)
{
  if(input.format().model != color_model::rgb || !(lower >= 0 && upper <= 1 && lower < upper))
    throw std::invalid_argument("invalid gamut check");
  const auto space = _linear(target);
  const auto transfer = dt_colorspaces_hdr_transfer(target.settings.type);
  auto wanted = space == DT_COLORSPACE_NONE ? rgb_to_lab(input, working) : _convert(input, working, space);
  auto made = wanted;
  constexpr float tolerance = 8.f / 65536;
  float high = (transfer == DT_HDR_PQ ? DT_HDR_PQ_PEAK_SCALE : 1.f)
               * (upper == 1 ? 1.f + tolerance : upper);
  if(space == DT_COLORSPACE_NONE)
  {
    const auto profile = _open(output_icc(target).value());
    const profile_handle lab(cmsCreateLab4Profile(nullptr), cmsCloseProfile);
    if(!lab) throw std::runtime_error("cannot create Lab profile");
    const bool ink = target.model == color_model::cmyk;
    const auto format = ink ? TYPE_CMYK_16 : TYPE_RGBA_16;
    const auto codes = _icc<std::uint16_t>(wanted, ink ? _inks : input.format(), lab.get(), TYPE_LabA_FLT,
                                            profile.get(), format, INTENT_RELATIVE_COLORIMETRIC, false);
    made = _icc<float>(codes, wanted.format(), profile.get(), format, lab.get(), TYPE_LabA_FLT,
                       INTENT_RELATIVE_COLORIMETRIC, false);
    const auto lightness = [](float y) {
      const cmsCIEXYZ xyz{0, y, 0};
      cmsCIELab value;
      cmsXYZ2Lab(cmsD50_XYZ(), &value, &xyz);
      return float(value.L);
    };
    lower = lightness(lower);
    high = lightness(upper == 1 ? 1.001f : upper);
  }
  auto flags = sample_buffer<std::uint8_t>::allocate(input.bounds(), {color_model::none, channel_role::gamut},
                                                     input.grid());
  if(dt_hl_gamut_flags_cpu(wanted.raw(), made.raw(), space == DT_COLORSPACE_NONE, transfer, 1, lower,
                           high, high, high, tolerance, 1e-6f, flags.raw()))
    throw std::runtime_error("gamut check failed");
  return flags;
}
}
