/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"
#include "codecs/icc.h"

#include "dt_hl_bound_samples_cpu.h"
#include "dt_hl_hdr_to_hdr_cpu.h"
#include "dt_hl_restore_alpha_cpu.h"

#include "dt_hl_reorient_cpu.h"
#include "dt_hl_unpack_f16_cpu.h"
#include "dt_hl_unpack_f32_cpu.h"
#include "dt_hl_unpack_u16_cpu.h"
#include "dt_hl_unpack_u8_cpu.h"

#include <HalideBuffer.h>
#include <exiv2/exiv2.hpp>
#include <lcms2.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace dt
{
using icc_handle = std::unique_ptr<void, decltype (&cmsCloseProfile)>;

static pinned_asset
_profile (const cmsCIExyY &white, const cmsCIExyYTRIPLE &primaries,
          cmsToneCurve *curve)
{
  if (!curve)
    throw std::bad_alloc ();
  cmsToneCurve *curves[]{ curve, curve, curve };
  const icc_handle icc (cmsCreateRGBProfile (&white, &primaries, curves),
                        cmsCloseProfile);
  cmsFreeToneCurve (curve);
  cmsUInt32Number length = 0;
  if (!icc || !cmsSaveProfileToMem (icc.get (), nullptr, &length))
    throw std::runtime_error ("cannot create working profile");
  std::vector<std::uint8_t> bytes (length);
  if (!cmsSaveProfileToMem (icc.get (), bytes.data (), &length))
    throw std::runtime_error ("cannot encode working profile");

  // the generated profile's content identity must not depend on wall time.
  // built-ins use 2000-01-01 UTC in the big-endian ICC date field.
  constexpr std::uint8_t epoch[]{ 7, 208, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0 };
  static_assert (sizeof (epoch) == sizeof (cmsDateTimeNumber));
  std::memcpy (bytes.data () + offsetof (cmsICCHeader, date), epoch,
               sizeof (epoch));
  return pinned_asset (bytes);
}

pinned_asset
builtin_icc (dt_colorspaces_color_profile_type_t type)
{
  // primaries and shapers from common/colorspaces.c:55-96,403-482
  constexpr cmsCIExyY d65{ .31271, .32902, 1 }, d50{ .34567, .35850, 1 };
  constexpr cmsCIExyYTRIPLE rec709{ { .64, .33, 1 },
                                    { .30, .60, 1 },
                                    { .15, .06, 1 } };
  constexpr cmsCIExyYTRIPLE rec2020{ { .708, .292, 1 },
                                     { .17, .797, 1 },
                                     { .131, .046, 1 } };
  constexpr cmsCIExyYTRIPLE p3{ { .68, .32, 1 },
                                { .265, .69, 1 },
                                { .15, .06, 1 } };
  constexpr cmsCIExyYTRIPLE adobe{ { .64, .33, 1 },
                                   { .21, .71, 1 },
                                   { .15, .06, 1 } };
  constexpr cmsCIExyYTRIPLE photo{ { .734699, .265301, 1 },
                                   { .159597, .840403, 1 },
                                   { .036598, .000105, 1 } };
  constexpr double srgb[]{ 2.4, 1 / 1.055, .055 / 1.055, 1 / 12.92, .04045 };
  constexpr double video[]{ 1 / .45, 1 / 1.099, .099 / 1.099, 1 / 4.5, .081 };
  const auto curve = [] (const double *parameters)
    { return cmsBuildParametricToneCurve (nullptr, 4, parameters); };
  static const std::pair<dt_colorspaces_color_profile_type_t, pinned_asset>
      profiles[]{
        { DT_COLORSPACE_LIN_REC709,
          _profile (d65, rec709, cmsBuildGamma (nullptr, 1)) },
        { DT_COLORSPACE_LIN_REC2020,
          _profile (d65, rec2020, cmsBuildGamma (nullptr, 1)) },
        { DT_COLORSPACE_SRGB, _profile (d65, rec709, curve (srgb)) },
        { DT_COLORSPACE_SRGB_TRC_REC2020,
          _profile (d65, rec2020, curve (srgb)) },
        { DT_COLORSPACE_DISPLAY_P3, _profile (d65, p3, curve (srgb)) },
        { DT_COLORSPACE_REC709, _profile (d65, rec709, curve (video)) },
        { DT_COLORSPACE_ADOBERGB,
          _profile (d65, adobe, cmsBuildGamma (nullptr, 2.19921875)) },
        { DT_COLORSPACE_PROPHOTO_RGB,
          _profile (d50, photo, cmsBuildGamma (nullptr, 1)) }
      };
  for (const auto &[id, profile] : profiles)
    if (id == type)
      return profile;
  throw std::invalid_argument ("unsupported built-in ICC profile");
}

pinned_asset
linear_icc (dt_colorspaces_color_profile_type_t working)
{
  if (!linear_working (working))
    throw std::invalid_argument ("unsupported linear working profile");
  return builtin_icc (working);
}

std::array<float, 9>
linear_primaries (const pinned_asset &profile)
{
  const auto from = icc::open (profile);
  const icc_handle xyz (cmsCreateXYZProfile (), cmsCloseProfile);
  if (cmsGetColorSpace (from.get ()) != cmsSigRgbData)
    throw std::invalid_argument ("expected an RGB profile");
  const std::unique_ptr<void, decltype (&cmsDeleteTransform)> transform (
      cmsCreateTransform (from.get (), TYPE_RGB_DBL, xyz.get (), TYPE_XYZ_DBL,
                          INTENT_RELATIVE_COLORIMETRIC,
                          cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE),
      cmsDeleteTransform);
  if (!transform)
    throw std::invalid_argument ("unsupported input profile transform");
  using triple = std::array<double, 3>;
  const auto at = [&] (const triple &rgb)
    {
      triple out;
      cmsDoTransform (transform.get (), rgb.data (), out.data (), 1);
      return out;
    };
  const triple columns[]{ at ({ 1, 0, 0 }), at ({ 0, 1, 0 }),
                          at ({ 0, 0, 1 }) };
  for (const triple &probe :
       { triple{ 0, 0, 0 }, { .5, .25, .125 }, { .1, .7, .3 } })
    {
      const auto found = at (probe);
      for (int j = 0; j < 3; ++j)
        if (!(std::abs (found[j] - probe[0] * columns[0][j]
                        - probe[1] * columns[1][j] - probe[2] * columns[2][j])
              < 1e-3))
          throw std::invalid_argument (
              "the profile of a sensor must be linear");
    }
  std::array<float, 9> result;
  for (int i = 0; i < 9; ++i)
    result[i] = float (columns[i / 3][i % 3]);
  return result;
}

pinned_asset
input_profile (const std::array<double, 8> &xy, double exponent)
{
  // xy pairs in red, green, blue and white order
  if (!(std::isfinite (exponent) && exponent > 0)
      || !std::ranges::all_of (xy,
                               [] (double v) { return std::isfinite (v); }))
    throw std::invalid_argument ("invalid input chromaticities");
  return _profile (
      { xy[6], xy[7], 1 },
      { { xy[0], xy[1], 1 }, { xy[2], xy[3], 1 }, { xy[4], xy[5], 1 } },
      cmsBuildGamma (nullptr, exponent));
}

dt_colorspaces_color_profile_type_t
input_cicp (int primaries, int transfer)
{
  if (primaries == 1)
    {
      if (transfer == 8)
        return DT_COLORSPACE_LIN_REC709;
      if (transfer == 13)
        return DT_COLORSPACE_SRGB;
      if (transfer == 1)
        return DT_COLORSPACE_REC709;
    }
  if (primaries == 9)
    {
      if (transfer == 8)
        return DT_COLORSPACE_LIN_REC2020;
      if (transfer == 13)
        return DT_COLORSPACE_SRGB_TRC_REC2020;
      if (transfer == 16)
        return DT_COLORSPACE_PQ_REC2020;
      if (transfer == 18)
        return DT_COLORSPACE_HLG_REC2020;
    }
  if (primaries == 12)
    {
      if (transfer == 13)
        return DT_COLORSPACE_DISPLAY_P3;
      if (transfer == 16)
        return DT_COLORSPACE_PQ_P3;
      if (transfer == 18)
        return DT_COLORSPACE_HLG_P3;
    }
  throw std::invalid_argument ("unsupported CICP primaries or transfer");
}

void
read_exif (input_facts &facts, encoded_bytes bytes)
{
  if (bytes.size () >= 6 && !std::memcmp (bytes.data (), "Exif\0\0", 6))
    bytes = bytes.subspan (6);
  Exiv2::ExifData data;
  if (bytes.size () < 8
      || Exiv2::ExifParser::decode (data, bytes.data (), bytes.size ())
             == Exiv2::invalidByteOrder)
    throw std::invalid_argument ("invalid EXIF metadata");
  for (const auto &tag : data)
    {
      const auto key = tag.key ();
      if (key == "Exif.Image.Orientation")
        {
          const auto value = tag.toInt64 ();
          if (value < 1 || value > 8)
            throw std::invalid_argument ("invalid EXIF orientation");
          facts.exif_orientation = int (value);
        }
      else if (key == "Exif.Image.Make")
        facts.make = tag.toString ();
      else if (key == "Exif.Image.Model")
        facts.model = tag.toString ();
      else if (key == "Exif.Photo.ExposureBiasValue")
        {
          facts.camera_bias = tag.toFloat ();
          if (!std::isfinite (facts.camera_bias))
            throw std::invalid_argument ("invalid EXIF exposure");
        }
    }
}

input_facts
decode_context::facts (image_decoder decoder, int width, int height) const
{
  if (quality == decode_quality::camera_preview
      && decoder != image_decoder::camera_jpeg)
    throw std::invalid_argument ("missing camera preview");
  if (width <= 0 || height <= 0)
    throw std::invalid_argument ("invalid image dimensions");
  input_facts f{};
  f.full = f.active = { 0, 0, width, height };
  f.quality = quality;
  f.decoder = decoder;
  return f;
}

void
decode_context::admit_rgb (pixel_rect full, std::size_t extra_bytes) const
{
  full.validate ();
  const auto pixels = std::size_t (full.width) * full.height;
  if (pixels > INT_MAX / (4 * sizeof (float)))
    throw std::length_error ("image exceeds Halide buffer limit");
  const auto peak = 2 * pixels * 4 * sizeof (float);
  if (extra_bytes > SIZE_MAX - peak)
    throw std::length_error ("invalid decoder allocation");
  if (admit)
    admit (peak + extra_bytes);
}

template <typename T>
image_buffer
unpack_samples (pixel_rect full, std::span<const T> samples, int channels,
                float scale, unpack_options options)
{
  const auto n = std::size_t (full.width) * full.height;
  if (channels < 1 || channels > 4 || samples.size () != n * channels
      || (options.half && !std::is_same_v<T, std::uint16_t>))
    throw std::invalid_argument ("invalid sample layout");
  auto result = image_buffer::allocate (
      full, { color_model::rgb, channel_role::alpha });
  const halide_dimension_t dims[]{
    { full.x, full.width, options.planar ? 1 : channels, 0 },
    { full.y, full.height, options.planar ? full.width : full.width * channels,
      0 },
    { 0, channels, options.planar ? int (n) : 1, 0 }
  };
  Halide::Runtime::Buffer<const T, 3> input (samples.data (), 3, dims);
  input.set_host_dirty ();
  const auto kernel = options.half                       ? dt_hl_unpack_f16_cpu
                      : std::is_same_v<T, float>         ? dt_hl_unpack_f32_cpu
                      : std::is_same_v<T, std::uint16_t> ? dt_hl_unpack_u16_cpu
                                                         : dt_hl_unpack_u8_cpu;
  if (kernel (input.raw_buffer (), scale, options.premultiplied,
              options.invert_gray, int (options.lab), result.raw ()))
    throw std::runtime_error ("sample unpack failed");
  return result;
}

template image_buffer unpack_samples (pixel_rect, std::span<const float>, int,
                                      float, unpack_options);
template image_buffer unpack_samples (pixel_rect,
                                      std::span<const std::uint16_t>, int,
                                      float, unpack_options);
template image_buffer unpack_samples (pixel_rect,
                                      std::span<const std::uint8_t>, int,
                                      float, unpack_options);

// NaN becomes 0, and infinity as bright as light can be. everything after the
// decoder relies on it
static void
_bound (const image_buffer &image)
{
  const auto r = image.bounds ();
  const halide_dimension_t rows[]{ { 0, r.width * image.channels (), 1, 0 },
                                   { 0, r.height, image.row_stride (), 0 } };
  Halide::Runtime::Buffer<float, 2> samples (
      reinterpret_cast<float *> (image.raw ()->host), 2, rows);
  if (dt_hl_bound_samples_cpu (samples))
    throw std::runtime_error ("sample check failed");
}

static image_buffer
_to_working (const image_buffer &image, const pinned_asset &source,
             const pinned_asset &target, const decode_admission &admit)
{
  if (source.id () == target.id ())
    return image;
  auto open = [] (const pinned_asset &profile)
    {
      const auto bytes = profile.bytes ();
      if (bytes.size () > UINT32_MAX)
        throw std::invalid_argument ("invalid ICC length");
      icc_handle handle (cmsOpenProfileFromMem (bytes.data (), bytes.size ()),
                         cmsCloseProfile);
      if (!handle)
        throw std::invalid_argument ("invalid input profile");
      return handle;
    };
  const auto input = open (source), output = open (target);
  const auto space = cmsGetColorSpace (input.get ());
  const bool gray = space == cmsSigGrayData;
  if (!gray && space != cmsSigRgbData)
    throw std::invalid_argument ("expected an RGB or gray profile");
  // gray is replicated to RGB on unpack. skip both copies and restore the
  // original alpha.
  const auto format = gray ? TYPE_GRAY_FLT | EXTRA_SH (3) : TYPE_RGBA_FLT;
  const std::unique_ptr<void, decltype (&cmsDeleteTransform)> transform (
      cmsCreateTransform (input.get (), format, output.get (), TYPE_RGBA_FLT,
                          INTENT_RELATIVE_COLORIMETRIC,
                          (gray ? 0 : cmsFLAGS_COPY_ALPHA) | cmsFLAGS_NOCACHE),
      cmsDeleteTransform);
  if (!transform)
    throw std::invalid_argument ("unsupported input profile transform");
  const auto bounds = image.bounds ();
  auto result = image_buffer::allocate (bounds, image.format ());
  cmsDoTransformLineStride (transform.get (), image.raw ()->host,
                            result.raw ()->host, bounds.width, bounds.height,
                            image.row_stride () * sizeof (float),
                            result.row_stride () * sizeof (float), 0, 0);
  result.raw ()->set_host_dirty ();
  if (!gray)
    return result;
  if (admit)
    admit (std::size_t (bounds.width) * bounds.height * 4 * sizeof (float));
  auto rgba = image_buffer::allocate (bounds, image.format ());
  if (dt_hl_restore_alpha_cpu (result.raw (), image.raw (), rgba.raw ()))
    throw std::runtime_error ("cannot restore gray alpha");
  return rgba;
}

static decoded_image
_oriented (source_id id, input_facts f, image_buffer pixels)
{
  if (f.exif_orientation != 1)
    {
      const grid_map map (f.full, f.exif_orientation);
      auto oriented = image_buffer::allocate (map.bounds (), pixels.format ());
      if (dt_hl_reorient_cpu (pixels.raw (), map.transpose, map.x0, map.y0,
                              map.dx, map.dy, oriented.raw ()))
        throw std::runtime_error ("image orientation failed");
      pixels = std::move (oriented);
    }
  return { id, std::move (f), std::move (pixels) };
}

decoded_image
decode_context::finish_cmyk (input_facts f, const void *interleaved, int bits,
                             bool inverted) const
{
  const auto &chosen = color.assigned.type == DT_COLORSPACE_NONE
                           ? f.embedded_profile
                           : color.assigned.icc;
  if (!chosen)
    throw std::invalid_argument ("CMYK input requires an ICC profile");
  const auto profile = chosen->bytes ();
  const auto working_profile = linear_icc (color.working);
  const auto linear = working_profile.bytes ();
  const icc_handle input (
      cmsOpenProfileFromMem (profile.data (), profile.size ()),
      cmsCloseProfile);
  const icc_handle output (
      cmsOpenProfileFromMem (linear.data (), linear.size ()), cmsCloseProfile);
  if (!input || !output || cmsGetColorSpace (input.get ()) != cmsSigCmykData)
    throw std::invalid_argument ("invalid CMYK profile");

  const auto format = bits == 16 ? TYPE_CMYK_16
                      : inverted ? TYPE_CMYK_8_REV
                                 : TYPE_CMYK_8;
  const std::unique_ptr<void, decltype (&cmsDeleteTransform)> transform (
      cmsCreateTransform (input.get (), format, output.get (), TYPE_RGB_FLT,
                          INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOCACHE),
      cmsDeleteTransform);
  if (!transform)
    throw std::invalid_argument ("unsupported CMYK input transform");
  const auto count = f.full.width * f.full.height;
  f.working = color.working;
  auto convert = [&]
    {
      std::vector<float> rgb (3 * count);
      cmsDoTransform (transform.get (), interleaved, rgb.data (), count);
      return unpack_samples<float> (f.full, rgb, 3, 1.f);
    };
  auto image = convert ();
  return _oriented (source.id (), std::move (f), std::move (image));
}

decoded_image
decode_context::finish_rgb (input_facts f, image_buffer pixels,
                            dt_colorspaces_color_profile_type_t fallback) const
{
  if (pixels.bounds () != f.full
      || pixels.format ()
             != sample_format{ color_model::rgb, channel_role::alpha })
    throw std::invalid_argument ("invalid decoded RGB frame");
  // before a matrix mixes the channels
  _bound (pixels);
  const auto &assigned = color.assigned;
  const bool replaced = assigned.type != DT_COLORSPACE_NONE;
  if (replaced && fallback == DT_COLORSPACE_LAB)
    throw std::invalid_argument ("Lab samples take no input profile");
  if (replaced)
    fallback = assigned.type;
  const auto &profile = replaced ? assigned.icc : f.embedded_profile;
  const auto target = linear_icc (color.working);
  f.working = color.working;
  if (fallback == DT_COLORSPACE_LAB)
    {
      const auto bytes = target.bytes ();
      const icc_handle lab (cmsCreateLab4Profile (nullptr), cmsCloseProfile);
      const icc_handle linear (
          cmsOpenProfileFromMem (bytes.data (), bytes.size ()),
          cmsCloseProfile);
      if (!lab || !linear)
        throw std::runtime_error ("unavailable Lab conversion");
      const std::unique_ptr<void, decltype (&cmsDeleteTransform)> transform (
          cmsCreateTransform (lab.get (), TYPE_LabA_FLT, linear.get (),
                              TYPE_RGBA_FLT, INTENT_RELATIVE_COLORIMETRIC,
                              cmsFLAGS_COPY_ALPHA | cmsFLAGS_NOCACHE),
          cmsDeleteTransform);
      if (!transform)
        throw std::invalid_argument ("unsupported Lab conversion");
      auto rgb = image_buffer::allocate (f.full, pixels.format ());
      cmsDoTransform (transform.get (), pixels.raw ()->host, rgb.raw ()->host,
                      f.full.width * f.full.height);
      rgb.raw ()->set_host_dirty ();
      pixels = std::move (rgb);
    }
  else if (profile)
    pixels = _to_working (pixels, *profile, target, admit);
  else if (const auto transfer = dt_colorspaces_hdr_transfer (fallback))
    {
      auto linear = image_buffer::allocate (f.full, pixels.format ());
      if (dt_hl_hdr_to_hdr_cpu (pixels.raw (), 1, 0, 0, 0, 1, 0, 0, 0, 1,
                                transfer, DT_HDR_NONE, linear.raw ()))
        throw std::runtime_error ("HDR input transfer failed");
      static const auto p3 = input_profile (
          { .68, .32, .265, .69, .15, .06, .31271, .32902 }, 1);
      const bool wide = fallback == DT_COLORSPACE_PQ_REC2020
                        || fallback == DT_COLORSPACE_HLG_REC2020;
      pixels = std::move (linear);
      pixels = _to_working (pixels,
                            wide ? linear_icc (DT_COLORSPACE_LIN_REC2020) : p3,
                            target, admit);
    }
  else
    pixels = _to_working (pixels, builtin_icc (fallback), target, admit);

  return _oriented (source.id (), std::move (f), std::move (pixels));
}

decoded_image
decode_source (const pinned_source &source, decode_quality quality,
               const decode_color &color, const decode_admission &admit)
{
  const auto &codec = select_decoder (source.bytes ());
  auto image = codec.read ({ source, quality, color, admit });
  image.facts.assigned = color.assigned;
  // a sensor, or a curve of the input profile
  if (const auto *samples = std::get_if<image_buffer> (&image.pixels))
    _bound (*samples);
  return image;
}
}
