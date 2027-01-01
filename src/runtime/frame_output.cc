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

#include "dt_hl_device_summary_cpu.h"
#include "dt_hl_display_gamut_cpu.h"
#include "dt_hl_frame_rgb_cpu.h"
#include "dt_hl_gamut_flags_cpu.h"
#include "dt_hl_gamut_plane_cpu.h"
#include "dt_hl_gamut_warning_cpu.h"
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
    case DT_COLORSPACE_BRG:
      return DT_COLORSPACE_BRG;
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

static std::array<float, 9>
_matrix (profile_type source, profile_type destination)
{
  if (source == destination)
    return { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  return matrix_between (output_primaries (source),
                         output_primaries (destination));
}

static image_buffer
_convert (const image_buffer &input, sample_format format,
          const std::array<float, 9> &m, float headroom, int srgb)
{
  auto output
      = image_buffer::allocate (input.bounds (), format, input.grid ());
  if (dt_hl_frame_rgb_cpu (input.raw (), m[0], m[1], m[2], m[3], m[4], m[5],
                           m[6], m[7], m[8], headroom, srgb, output.raw ()))
    throw std::runtime_error ("Halide frame conversion failed");
  return output;
}

static image_buffer
_convert (const image_buffer &input, profile_type from, profile_type to,
          float headroom = 0, int srgb = 0)
{
  return _convert (input, input.format (), _matrix (from, to), headroom, srgb);
}

static image_buffer
_xyz (const image_buffer &input, profile_type from, xyz_encoding tag)
{
  const auto &space = working_profile (from);
  const auto matrix = tag == xyz_encoding::icc_d50
                          ? space.to_xyz
                          : matrix_between (space, cicp_xyz ());
  return _convert (input, { color_model::xyz, input.format ().role }, matrix,
                   0, 0);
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
  if (target.model == color_model::xyz)
    return _xyz (input, encoding, xyz_encoding::icc_d50);
  if (const auto space = _linear (target); space != DT_COLORSPACE_NONE)
    {
      const auto transfer = dt_colorspaces_hdr_transfer (target.settings.type);
      if (!transfer && !target.linear_rgb)
        return _convert (input, encoding, space, 1.f, 1);
      const auto rgb
          = encoding == space ? input : _convert (input, encoding, space);
      return transfer ? _hdr (rgb, DT_HDR_NONE, transfer) : rgb;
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

image_buffer
output_rgb (const render_request &request, const image_buffer &working)
{
  const auto &target = request.delivery;
  const auto source = request.closure.root->working;
  if (target.model != color_model::rgb)
    return _convert (working, source, DT_COLORSPACE_LIN_REC2020);
  return _encode (working, source, target);
}

static image_buffer
_decode_rgb (const image_buffer &input, const bound_target &target,
             profile_type destination)
{
  if (target.model != color_model::rgb)
    return _convert (input, DT_COLORSPACE_LIN_REC2020, destination);
  const auto space = _linear (target);
  if (space == DT_COLORSPACE_NONE)
    {
      const auto profile = icc::open (output_icc (target).value ());
      const auto light = icc::open (linear_icc (destination));
      return icc::transform<float> (input, input.format (), profile.get (),
                                    TYPE_RGBA_FLT, light.get (), TYPE_RGBA_FLT,
                                    INTENT_RELATIVE_COLORIMETRIC, false);
    }
  const auto transfer = dt_colorspaces_hdr_transfer (target.settings.type);
  auto light = transfer            ? _hdr (input, transfer, DT_HDR_NONE)
               : target.linear_rgb ? input
                                   : _convert (input, space, space, 0, -1);
  return space == destination ? light : _convert (light, space, destination);
}

std::optional<device_values>
pick_device (const scope_image &samples, pixel_rect region)
{
  if (!samples.device)
    return {};
  const auto pixels = samples.device->crop (region);
  const int channels = pixels.format ().model == color_model::cmyk ? 4 : 3;
  Halide::Runtime::Buffer<float, 2> table (4, 3);
  if (dt_hl_device_summary_cpu (pixels.raw (), region.x, region.width,
                                channels, table.raw_buffer ()))
    throw std::runtime_error ("device sample failed");
  return device_values{
    channels,
    { table (0, 0), table (1, 0), table (2, 0), table (3, 0) },
    { table (0, 1), table (1, 1), table (2, 1), table (3, 1) },
    { table (0, 2), table (1, 2), table (2, 2), table (3, 2) }
  };
}

image_buffer
scope_linear (const scope_image &samples, profile_type destination)
{
  return _decode_rgb (samples.codes, samples.target, destination);
}

image_buffer
working_rgb (const render_request &request, const image_buffer &output)
{
  return _decode_rgb (output, request.delivery, request.closure.root->working);
}

static void
_check_output (const render_request &request, const evaluated_image &image)
{
  if (image.pixels.format ().model != color_model::rgb)
    throw std::invalid_argument ("frame requires RGB");
  if (image.output && *image.output != request.delivery)
    throw std::invalid_argument (
        "different output profile after output effects");
}

image_buffer
delivery_channels (const render_request &request, const evaluated_image &image,
                   xyz_encoding xyz)
{
  _check_output (request, image);
  if (request.delivery.model == color_model::xyz)
    return _xyz (image.pixels,
                 image.output ? DT_COLORSPACE_LIN_REC2020
                              : request.closure.root->working,
                 xyz);
  const auto rgb
      = image.output ? image.pixels : output_rgb (request, image.pixels);
  return request.delivery.model == color_model::cmyk
             ? _encode (rgb, DT_COLORSPACE_LIN_REC2020, request.delivery)
             : rgb;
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

image_buffer
scope_primaries (const scope_image &samples)
{
  const auto &target = samples.target;
  if (target.linear_rgb)
    return samples.codes;
  if (const auto space = _linear (target); space != DT_COLORSPACE_NONE)
    return scope_linear (samples, space);
  const auto profile = output_icc (target).value ();
  const auto source = icc::open (profile);
  const auto light = icc::open (profile);
  _linearize (light.get ());
  return icc::transform<float> (
      samples.codes, samples.codes.format (), source.get (), TYPE_RGBA_FLT,
      light.get (), TYPE_RGBA_FLT, INTENT_RELATIVE_COLORIMETRIC, false);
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

static sample_buffer<std::uint16_t>
_words (const image_buffer &channels)
{
  auto words = sample_buffer<std::uint16_t>::allocate (
      channels.bounds (), channels.format (), channels.grid ());
  if (dt_hl_pack_u16_cpu (channels.raw (), 0, 0, 65535, words.raw ()))
    throw std::runtime_error ("quantization failed");
  return words;
}

enum class gamut_check
{
  profile,
  output,
  device
};

template <typename T>
static sample_buffer<T>
_flags (const image_buffer &input, profile_type working,
        const bound_target &target, float lower, float upper,
        gamut_check check, auto kernel)
{
  const bool proof = check == gamut_check::device;
  const bool rgb
      = check == gamut_check::profile
            ? _linear (target) != DT_COLORSPACE_NONE
            : target.model == color_model::rgb
                  && (!proof || target.device == device_kind::matrix_display);
  const auto matrix = rgb ? delivery_primaries (target) : std::nullopt;
  const auto transfer
      = proof ? DT_HDR_NONE
              : dt_colorspaces_hdr_transfer (target.settings.type);
  float tolerance = 8.f / 65536, black = 1e-6f;
  float high = upper;
  auto wanted = input, made = input;
  if (matrix)
    {
      if (check == gamut_check::output)
        {
          // relative ICC precision and absolute Lab noise,
          // iop/colorout.c:781-813
          const auto &m = matrix->from_xyz;
          float rows = 0;
          for (int c = 0; c < 3; ++c)
            rows = std::max (rows, std::abs (m[c]) + std::abs (m[c + 3])
                                       + std::abs (m[c + 6]));
          tolerance = rows / 65536.f;
          black = rows * (27.f / 24389.f) / 262144.f;
        }
      const float most
          = proof ? target.settings.peak / DT_HDR_REFERENCE_WHITE_NITS
            : transfer == DT_HDR_PQ ? DT_HDR_PQ_PEAK_SCALE
                                    : 1.f;
      high = most * (upper == 1 ? 1.f + tolerance : upper);
      if (_linear (target) != working)
        wanted = _convert (
            input, input.format (),
            matrix_between (output_primaries (working), *matrix), 0, 0);
    }
  else
    {
      wanted = on_host ([&] (device_chain &chain)
                          { return rgb_to_lab (chain, input, working); });
      const auto profile = icc::open (output_icc (target).value ());
      const icc::profile_handle lab (cmsCreateLab4Profile (nullptr),
                                     cmsCloseProfile);
      if (!lab)
        throw std::runtime_error ("cannot create Lab profile");
      const bool ink = target.model == color_model::cmyk;
      const auto format = _format (target);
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
  auto flags = sample_buffer<T>::allocate (
      input.bounds (), { color_model::none, channel_role::gamut },
      input.grid ());
  if (kernel (wanted.raw (), made.raw (), !matrix, transfer, lower, high,
              tolerance, black, flags.raw ()))
    throw std::runtime_error ("gamut check failed");
  return flags;
}

sample_buffer<std::uint8_t>
gamut_flags (const image_buffer &input, profile_type working,
             const bound_target &target, float lower, float upper)
{
  if (input.format ().model != color_model::rgb
      || !(lower >= 0 && upper <= 1 && lower < upper))
    throw std::invalid_argument ("invalid gamut check");
  return _flags<std::uint8_t> (input, working, target, lower, upper,
                               gamut_check::profile, dt_hl_gamut_flags_cpu);
}

static image_buffer
_warning_plane (const image_buffer &input, profile_type working,
                const bound_target &target, const gamut_warning &warning,
                gamut_check check)
{
  return _flags<float> (input, working, target, std::exp2 (warning.lower),
                        warning.upper / 100.f, check, dt_hl_gamut_plane_cpu);
}

std::optional<image_buffer>
output_gamut (const render_request &request, const image_buffer &working)
{
  if (!request.warns_output ())
    return {};
  return _warning_plane (working, request.closure.root->working,
                         request.delivery, *request.options.gamut,
                         gamut_check::output);
}

struct proof_readout
{
  bool scope;
  const gamut_warning *warning;
  std::optional<image_buffer> gamut{};
  std::optional<image_buffer> relative{};
  std::optional<sample_buffer<std::uint16_t>> device{};
};

// the device consumes bounded delivery codes, including already separated ink,
// before a return to light (common/color_output.c:395-412,476-486)
static sample_buffer<std::uint16_t>
_to_device (const image_buffer &input, cmsHPROFILE linear,
            const bound_target &delivery, const bound_target &target,
            cmsHPROFILE device, bool encoded, proof_readout &readout)
{
  const auto space = _linear (delivery);
  const auto transfer = dt_colorspaces_hdr_transfer (delivery.settings.type);
  const auto source = icc::open (transfer ? builtin_icc (space)
                                          : output_icc (delivery).value ());
  if (transfer && space == DT_COLORSPACE_DISPLAY_P3)
    _linearize (source.get ());
  const auto codes = [&]
    {
      if (encoded || transfer)
        return _words (input);
      if (space == DT_COLORSPACE_NONE)
        return _separate (input, linear, delivery, source.get ());
      return _words (_encode (input, space, delivery));
    }();
  if (readout.scope && delivery.model == color_model::cmyk)
    readout.device = codes;
  if (readout.warning)
    {
      // compare the delivered light to the device before its conversion
      const auto light = [&]
        {
          if (encoded)
            return _decode_rgb (input, delivery, DT_COLORSPACE_LIN_REC2020);
          if (space != DT_COLORSPACE_NONE)
            return _convert (input, space, DT_COLORSPACE_LIN_REC2020);
          if (delivery.linear_rgb)
            return input;
          return icc::transform<float> (
              codes, input.format (), source.get (), _format (delivery),
              linear, TYPE_RGBA_FLT, INTENT_RELATIVE_COLORIMETRIC, false);
        }();
      readout.gamut = _warning_plane (light, DT_COLORSPACE_LIN_REC2020, target,
                                      *readout.warning, gamut_check::device);
    }
  return icc::transform<std::uint16_t> (
      codes, target.model == color_model::cmyk ? _inks : input.format (),
      source.get (), _format (delivery), device, _format (target),
      target.settings.intent, target.settings.bpc);
}

// a device has four ink channels or three RGB channels. the photographic
// alpha is restored separately after the return through the profile.
static image_buffer
_proof (const image_buffer &input, const bound_target &target, bool paper,
        bool simulated_display, proof_readout &readout,
        const bound_target *delivery = nullptr, bool encoded = false)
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
      if (simulated_display && readout.warning)
        readout.gamut
            = _warning_plane (readout.relative ? *readout.relative : input,
                              DT_COLORSPACE_LIN_REC2020, target,
                              *readout.warning, gamut_check::device);
      readout.relative.reset ();
      if (!target.linear_rgb)
        _linearize (device.get ());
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
      = delivery  ? _to_device (input, linear.get (), *delivery, target,
                                device.get (), encoded, readout)
        : encoded ? _words (input)
                  : _separate (input, linear.get (), target, device.get ());
  // readouts retain the real black of the medium, independently of paper
  if (readout.scope && target.device == device_kind::printer)
    readout.device = sent;
  const auto light = [&] (bool absolute, bool bpc)
    {
      const auto seen
          = icc::transform<float> (sent, input.format (), device.get (),
                                   format, linear.get (), TYPE_RGBA_FLT,
                                   absolute ? INTENT_ABSOLUTE_COLORIMETRIC
                                            : INTENT_RELATIVE_COLORIMETRIC,
                                   bpc);
      auto result = image_buffer::allocate (input.bounds (), input.format (),
                                            input.grid ());
      if (dt_hl_restore_alpha_cpu (seen.raw (), input.raw (), result.raw ()))
        throw std::runtime_error ("cannot restore alpha after proof");
      return result;
    };
  if (readout.scope || (readout.warning && !delivery))
    readout.relative = light (false, false);
  return light (paper, !paper);
}

static scope_image
_scope (const image_buffer &light, profile_type encoding,
        const bound_target &delivery)
{
  static const auto srgb
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_RELATIVE_COLORIMETRIC,
                       0, DT_HDR_REFERENCE_WHITE_NITS });
  const auto &target
      = delivery.model == color_model::rgb && delivery_primaries (delivery)
            ? delivery
            : srgb;
  const auto space = _linear (target);
  if (space == DT_COLORSPACE_NONE)
    {
      const auto rgb
          = encoding == DT_COLORSPACE_LIN_REC2020
                ? light
                : _convert (light, encoding, DT_COLORSPACE_LIN_REC2020);
      return { _encode (rgb, DT_COLORSPACE_LIN_REC2020, target), target };
    }
  const auto rgb
      = space == encoding ? light : _convert (light, encoding, space);
  return { _encode (rgb, space, target), target };
}

image_buffer
warning_palette (const display_targets &display,
                 std::span<const std::array<float, 4>> colors)
{
  auto codes
      = image_buffer::allocate ({ 0, 0, int (colors.size ()), 1 },
                                { color_model::rgb, channel_role::alpha });
  for (int i = 0; i < std::ssize (colors); ++i)
    std::ranges::copy (colors[i], &codes (i, 0));
  if (display.tones == window_encoding::monitor)
    return codes;
  constexpr auto space = DT_COLORSPACE_LIN_REC709;
  const auto light = _decode_rgb (codes, display.window_profile (), space);
  return _encode (light, space, display.monitor);
}

static image_buffer
_mark (const render_frame &frame, int scheme,
       const std::optional<image_buffer> &delivery,
       const std::optional<image_buffer> &device)
{
  // window codes from develop/pixelpipe_hb.c:2428-2436
  using palette = std::array<std::array<float, 4>, 3>;
  constexpr std::array schemes{
    palette{ { { 0, 0, 0, 1 }, { 1, 1, 1, 1 }, { .5f, .5f, .5f, 1 } } },
    palette{ { { 1, 0, 0, 1 }, { 0, 0, 1, 1 }, { 0, 1, 1, 1 } } },
    palette{ { { .371f, .434f, .934f, 1 },
               { .512f, .934f, .371f, 1 },
               { .934f, .700f, .371f, 1 } } }
  };
  const auto colors = warning_palette (*frame.display, schemes[scheme]);
  const auto codes = encode_frame (frame);
  auto painted = image_buffer::allocate (codes.bounds (), codes.format (),
                                         codes.grid ());
  const auto &base = delivery ? *delivery : *device;
  const auto &extra = device ? *device : base;
  if (dt_hl_gamut_warning_cpu (codes.raw (), base.raw (), extra.raw (),
                               colors.raw (), painted.raw ()))
    throw std::runtime_error ("gamut warning failed");
  return painted;
}

std::optional<float>
render_frame::limited_peak () const
{
  if (!display)
    return {};
  const auto &proof = display->proof;
  const auto peak
      = proof ? std::min (delivery.settings.peak, proof->settings.peak)
              : delivery.settings.peak;
  // allow for uncertainty in the screen brightness (views/darkroom.c:848)
  const auto headroom
      = display->monitor.settings.peak / DT_HDR_REFERENCE_WHITE_NITS;
  if (headroom * 1.01f < peak / DT_HDR_REFERENCE_WHITE_NITS)
    return peak;
  return {};
}

static bool
_exceeds_display (const image_buffer &pixels, profile_type encoding,
                  const bound_target &view, const bound_target &monitor)
{
  // only a conversion between distinct matrix encodings has this diagnostic
  // (develop/frame.c:301-324). headroom and rendering intent are immaterial
  if (view.profile && monitor.profile
          ? view.profile->id () == monitor.profile->id ()
          : view.settings.type == monitor.settings.type)
    return false;
  const auto primaries = delivery_primaries (monitor);
  if (!primaries)
    return false;
  const auto m = matrix_between (output_primaries (encoding), *primaries);
  auto count = Halide::Runtime::Buffer<int, 0>::make_scalar ();
  if (dt_hl_display_gamut_cpu (pixels.raw (), m[0], m[1], m[2], m[3], m[4],
                               m[5], m[6], m[7], m[8], count.raw_buffer ()))
    throw std::runtime_error ("display gamut check failed");
  const auto bounds = pixels.bounds ();
  return count () > bounds.width * bounds.height / 1000;
}

render_frame
make_frame (const render_request &request, const evaluated_image &image,
            bool check_display)
{
  _check_output (request, image);
  // non-RGB files are presented through linear Rec.2020 (colorout.c:897-905)
  const auto &options = request.options;
  const auto &display = options.display;
  const auto &view = request.options.view;
  if (display && view && view->monitor_codes)
    {
      // keep the exact codes for the monitor and a linear copy for sampling
      const auto space = DT_COLORSPACE_LIN_REC2020;
      return { _decode_rgb (image.pixels, display->window_profile (), space),
               request.delivery,
               display,
               space,
               image.pixels,
               image.observations,
               {},
               true,
               image.readings };
    }
  static const auto wide = bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                                          DT_INTENT_RELATIVE_COLORIMETRIC, 0,
                                          DT_HDR_REFERENCE_WHITE_NITS });
  const auto &delivery = request.delivery.model == color_model::xyz && display
                             ? wide
                             : request.delivery;
  const bool encoded = image.output && delivery.model == color_model::rgb;
  auto encoding = image.output ? DT_COLORSPACE_LIN_REC2020
                               : request.closure.root->working;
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
  const bool direct = encoded && convert_device && !transfer;
  const bool overlay = options.show_mask && image.plane;
  const bool warn = options.gamut && !overlay && !image.channel;
  proof_readout readout{ options.scope,
                         warn && display->proof ? &*options.gamut : nullptr };
  std::optional<scope_image> scope;
  if (encoded)
    {
      if (options.scope && !display->proof
          && request.delivery.model == color_model::rgb
          && delivery.device == device_kind::matrix_display)
        scope = scope_image{ pixels, delivery };
      if (linear != DT_COLORSPACE_NONE)
        encoding = linear;
      if (!direct)
        {
          if (display && linear == DT_COLORSPACE_NONE && !delivery.linear_rgb)
            pixels
                = _proof (pixels, delivery,
                          display->paper && (!display->proof || same_medium),
                          false, readout, nullptr, true);
          else
            pixels = _decode_rgb (pixels, delivery, encoding);
          if (same_medium && delivery.linear_rgb)
            pixels = _proof (pixels, *display->proof, display->paper, true,
                             readout);
        }
    }
  else if (linear != DT_COLORSPACE_NONE)
    {
      convert (linear, transfer || delivery.linear_rgb ? 0.f : 1.f);
      if (display && transfer)
        {
          auto codes = _hdr (pixels, DT_HDR_NONE, transfer);
          if (options.scope && !display->proof)
            scope = scope_image{ codes, delivery };
          pixels = _hdr (codes, transfer, DT_HDR_NONE);
        }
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
                           shared_light, readout);
        }
    }

  bool exceeds = false;
  std::optional<image_buffer> monitor_codes;
  if (encoded && !display)
    monitor_codes = image.pixels;
  if (display)
    {
      if (convert_device)
        {
          pixels = _proof (pixels, *display->proof, display->paper, true,
                           readout, &delivery, direct);
          encoding = DT_COLORSPACE_LIN_REC2020;
        }
      else if (const auto &proof = display->proof; proof && !same_medium)
        {
          const auto device = _linear (*proof);
          if (device == DT_COLORSPACE_NONE)
            {
              if (encoding != DT_COLORSPACE_LIN_REC2020)
                convert (DT_COLORSPACE_LIN_REC2020);
              pixels = _proof (pixels, *proof, display->paper, true, readout);
            }
          else
            {
              if (display->paper)
                throw std::invalid_argument (
                    "paper simulation requires an output profile");
              if (warn)
                readout.gamut = _warning_plane (
                    readout.relative ? *readout.relative : pixels, encoding,
                    *proof, *options.gamut, gamut_check::device);
              readout.relative.reset ();
              convert (device,
                       proof->settings.peak / DT_HDR_REFERENCE_WHITE_NITS);
            }
        }
      else if (display->paper && linear != DT_COLORSPACE_NONE)
        throw std::invalid_argument (
            "paper simulation requires an output profile");

      if (options.scope && !scope)
        {
          scope = _scope (readout.relative ? *readout.relative : pixels,
                          encoding, request.delivery);
          scope->device = std::move (readout.device);
        }
      if (check_display && !overlay && !image.channel)
        {
          // develop/pixelpipe_hb.c:3940-3945 compares proof and print
          // renditions with the screen as linear Rec.2020
          const bool simulated
              = display->proof
                || delivery.device != device_kind::matrix_display;
          exceeds = _exceeds_display (
              pixels, encoding, simulated ? wide : delivery, display->monitor);
        }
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
          if (monitor == DT_COLORSPACE_DISPLAY_P3
              || monitor == DT_COLORSPACE_BRG)
            {
              monitor_codes = _encode (pixels, monitor, display->monitor);
              convert (DT_COLORSPACE_LIN_REC2020);
            }
        }
    }
  if (overlay || image.channel)
    {
      // the gray under a mask also uses window codes (iop/gamma.c:313-338)
      const auto window = display->window_profile ();
      const auto codes = monitor_codes ? *monitor_codes
                                       : _encode (pixels, encoding, window);
      const auto &plane = overlay ? *image.plane : *image.channel;
      const auto &probe = image.channel ? *image.channel : plane;
      auto painted = image_buffer::allocate (codes.bounds (), codes.format (),
                                             codes.grid ());
      if (dt_hl_mask_display_cpu (
              codes.raw (), plane.raw (), probe.raw (), int (overlay),
              image.channel ? int (options.channel->component) : -1,
              int (options.false_color), options.mask_mix,
              view ? view->mask_scale : 1.f, painted.raw ()))
        throw std::runtime_error ("mask display failed");
      monitor_codes = painted;
      pixels = _decode_rgb (painted, window, encoding);
    }
  render_frame frame{ std::move (pixels),
                      request.delivery,
                      display,
                      encoding,
                      std::move (monitor_codes),
                      image.observations,
                      image.channel,
                      overlay,
                      image.readings,
                      {},
                      std::move (scope),
                      exceeds };
  if (warn)
    {
      const auto flags
          = image.output ? image.gamut : output_gamut (request, image.pixels);
      if (flags || readout.gamut)
        frame.warnings
            = _mark (frame, options.gamut->colorscheme, flags, readout.gamut);
    }
  return frame;
}

mask_band
pick_band (const image_buffer &channel, mask_channel component,
           pixel_rect region, float boost)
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
  const auto [start, span] = mask_scale (component, boost);
  const float edge = span * .01f;
  const float inner = high - low < 2 * edge ? 0 : edge;
  mask_band band{ { low - edge, low + inner, high - inner, high + edge },
                  true,
                  wrap };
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
}
