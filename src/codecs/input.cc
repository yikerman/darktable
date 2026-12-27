/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/camera_facts.h"
#include "codecs/camera_matrices.h"
#include "codecs/decoders/decoder.h"
#include "codecs/dng_profile.h"
#include "codecs/icc.h"
#include "core/bound_target.h"

#include "dt_hl_bound_samples_cpu.h"
#include "dt_hl_hdr_to_hdr_cpu.h"
#include "dt_hl_lab_to_rgb_cpu.h"
#include "dt_hl_primaries_cpu.h"
#include "dt_hl_restore_alpha_cpu.h"
#include "dt_hl_sdr_to_rgb_cpu.h"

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

static void
_profile_text (const icc_handle &icc, cmsTagSignature tag, const char *value)
{
  const std::unique_ptr<cmsMLU, decltype (&cmsMLUfree)> text (
      cmsMLUalloc (nullptr, 1), cmsMLUfree);
  if (!text || !cmsMLUsetASCII (text.get (), "en", "US", value)
      || !cmsWriteTag (icc.get (), tag, text.get ()))
    throw std::runtime_error ("cannot name color profile");
}

static pinned_asset
_serialize (const icc_handle &icc, const char *name = nullptr)
{
  if (!icc)
    throw std::runtime_error ("cannot create color profile");
  if (name)
    _profile_text (icc, cmsSigProfileDescriptionTag, name);
  cmsUInt32Number length = 0;
  if (!cmsSaveProfileToMem (icc.get (), nullptr, &length))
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

static icc_handle
_rgb_profile (const cmsCIExyY &white, const cmsCIExyYTRIPLE &primaries,
              cmsToneCurve *curve)
{
  if (!curve)
    throw std::bad_alloc ();
  std::array curves{ curve, curve, curve };
  icc_handle icc (cmsCreateRGBProfile (&white, &primaries, curves.data ()),
                  cmsCloseProfile);
  cmsFreeToneCurve (curve);
  return icc;
}

static pinned_asset
_profile (const cmsCIExyY &white, const cmsCIExyYTRIPLE &primaries,
          cmsToneCurve *curve, const char *name = nullptr)
{
  return _serialize (_rgb_profile (white, primaries, curve), name);
}

static double
_pq (double code)
{
  const double e = std::pow (code, 1. / DT_HDR_PQ_M2);
  return std::pow (std::max (e - DT_HDR_PQ_C1, 0.)
                       / (DT_HDR_PQ_C2 - e * DT_HDR_PQ_C3),
                   1. / DT_HDR_PQ_M1);
}

static double
_hlg (double code)
{
  // the ICC shaper in common/colorspaces.c:359-384 includes black lift
  // and represents scene light, unlike the display transfer for pixels
  const double e = .96 * code + .04;
  return e <= .5 ? e * e / 3
                 : (std::exp ((e - .5599107295) / .17883277) + .28466892) / 12;
}

static pinned_asset
_hdr_profile (const cmsCIExyY &white, const cmsCIExyYTRIPLE &primaries,
              double (*decode) (double), const char *name)
{
  std::array<float, 4096> samples;
  // match the release build of common/colorspaces.c:393, where a
  // rounded float reciprocal affects the final 16-bit ICC entries
  constexpr float step = 1.f / (samples.size () - 1);
  for (std::size_t i = 0; i < samples.size (); ++i)
    samples[i] = std::min (decode (i * step), 1.);
  const auto icc
      = _rgb_profile (white, primaries,
                      cmsBuildTabulatedToneCurveFloat (
                          nullptr, samples.size (), samples.data ()));
  if (!icc)
    throw std::runtime_error ("cannot create color profile");
  cmsSetProfileVersion (icc.get (), 2.4);
  cmsSetHeaderFlags (icc.get (), cmsEmbeddedProfileTrue);
  _profile_text (icc, cmsSigCopyrightTag, "Public Domain");
  _profile_text (icc, cmsSigDeviceModelDescTag, name);
  _profile_text (icc, cmsSigDeviceMfgDescTag, "darktable");
  return _serialize (icc, name);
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
        { DT_COLORSPACE_BRG,
          _profile (d65, { rec709.Blue, rec709.Red, rec709.Green },
                    curve (srgb), "BRG") },
        { DT_COLORSPACE_XYZ,
          _serialize (icc_handle (cmsCreateXYZProfile (), cmsCloseProfile),
                      "darktable linear XYZ") },
        { DT_COLORSPACE_SRGB_TRC_REC2020,
          _profile (d65, rec2020, curve (srgb)) },
        { DT_COLORSPACE_PQ_REC2020,
          _hdr_profile (d65, rec2020, _pq, "PQ Rec2020 RGB") },
        { DT_COLORSPACE_HLG_REC2020,
          _hdr_profile (d65, rec2020, _hlg, "HLG Rec2020 RGB") },
        { DT_COLORSPACE_PQ_P3, _hdr_profile (d65, p3, _pq, "PQ P3 RGB") },
        { DT_COLORSPACE_HLG_P3, _hdr_profile (d65, p3, _hlg, "HLG P3 RGB") },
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

std::optional<std::array<float, 9>>
linear_primaries (const pinned_asset &profile)
{
  if (!linear_profile (profile))
    return {};
  const auto from = icc::open (profile);
  const icc_handle xyz (cmsCreateXYZProfile (), cmsCloseProfile);
  const std::unique_ptr<void, decltype (&cmsDeleteTransform)> transform (
      cmsCreateTransform (from.get (), TYPE_RGB_DBL, xyz.get (), TYPE_XYZ_DBL,
                          INTENT_RELATIVE_COLORIMETRIC,
                          cmsFLAGS_NOCACHE | cmsFLAGS_NOOPTIMIZE),
      cmsDeleteTransform);
  if (!transform)
    throw std::invalid_argument ("unsupported input profile transform");
  constexpr std::array<double, 9> unit{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
  std::array<double, 9> columns;
  cmsDoTransform (transform.get (), unit.data (), columns.data (), 3);
  std::array<float, 9> result;
  std::ranges::transform (columns, result.begin (),
                          [] (double v) { return float (v); });
  return result;
}

// it can be used by several threads
static std::shared_ptr<void>
_transform (cmsHPROFILE from, cmsUInt32Number in, const pinned_asset &to,
            cmsUInt32Number out)
{
  const auto output = icc::open (to);
  std::shared_ptr<void> result (
      cmsCreateTransform (
          from, in, output.get (), out, INTENT_RELATIVE_COLORIMETRIC,
          cmsFLAGS_NOCACHE
              | (T_EXTRA (in) == T_EXTRA (out) ? cmsFLAGS_COPY_ALPHA : 0)),
      [] (cmsHTRANSFORM transform)
        {
          if (transform)
            cmsDeleteTransform (transform);
        });
  if (!result)
    throw std::invalid_argument ("unsupported input profile transform");
  return result;
}

std::shared_ptr<void>
rgb_transform (const pinned_asset &from, const pinned_asset &to)
{
  const auto input = icc::open (from);
  if (cmsGetColorSpace (input.get ()) != cmsSigRgbData)
    throw std::invalid_argument ("expected an RGB profile");
  return _transform (input.get (), TYPE_RGBA_FLT, to, TYPE_RGBA_FLT);
}

void
check_input_profile (const pinned_asset &profile, const input_facts &facts)
{
  const auto linear = linear_icc (DT_COLORSPACE_LIN_REC2020);
  if (facts.raw ())
    {
      if (facts.kind () == input_kind::four_color
          || !facts.traits ().color_sensor ())
        throw std::invalid_argument ("this sensor takes no input profile");
      if (is_dcp (profile.bytes ()))
        read_dcp (profile.bytes ());
      else
        rgb_transform (profile, linear);
      return;
    }
  const auto input = icc::open (profile);
  const auto space = cmsGetColorSpace (input.get ());
  const auto file_space
      = facts.samples == color_model::lab    ? cmsSigLabData
        : facts.samples == color_model::cmyk ? cmsSigCmykData
        : facts.embedded_profile
            ? cmsGetColorSpace (icc::open (*facts.embedded_profile).get ())
            : cmsSigRgbData;
  if (file_space == cmsSigLabData)
    throw std::invalid_argument ("Lab samples take no input profile");
  // gray samples can be read as rgb as well
  if (space != file_space
      && !(space == cmsSigRgbData && file_space == cmsSigGrayData))
    throw std::invalid_argument (
        "the profile is for other samples than those of the file");
  _transform (input.get (),
              space == cmsSigCmykData   ? TYPE_CMYK_16
              : space == cmsSigGrayData ? TYPE_GRAY_FLT
                                        : TYPE_RGB_FLT,
              linear, TYPE_RGB_FLT);
}

std::string
profile_name (const pinned_asset &profile)
{
  try
    {
      if (is_dcp (profile.bytes ()))
        return read_dcp (profile.bytes ()).name;
      const auto icc = icc::open (profile);
      char name[256]{};
      cmsGetProfileInfoASCII (icc.get (), cmsInfoDescription, "en", "US", name,
                              sizeof name);
      return name;
    }
  catch (const std::invalid_argument &)
    {
      return {};
    }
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

const working_matrices &
cicp_xyz ()
{
  // H.273 primaries 10 have equal-energy white. cmsAdaptToIlluminant
  // between (1, 1, 1) and cmsD50_XYZ (), on each unit column
  static constexpr working_matrices e{
    { .9977812904f, -.0097573084f, -.0074293394f, -.0041521486f, 1.0183247541f,
      .0134630356f, -.0294291418f, -.0085674457f, .8188663038f },
    { 1.0025275077f, .0096811285f, .0089364769f, .0036108963f, .9819040540f,
      -.0161107895f, .0360675000f, .0106211685f, 1.2213531804f }
  };
  return e;
}

dt_colorspaces_color_profile_type_t
input_cicp (int primaries, int transfer)
{
  if (primaries == 10 && transfer == 8)
    return DT_COLORSPACE_XYZ;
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
admit_rgb_samples (pixel_rect full, std::size_t extra_bytes,
                   const decode_admission &admit)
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
  const int stride
      = options.row_stride ? options.row_stride : full.width * channels;
  if (channels < 1 || channels > 4 || stride < full.width * channels
      || samples.size () != std::size_t (stride) * full.height
      || (options.half && !std::is_same_v<T, std::uint16_t>))
    throw std::invalid_argument ("invalid sample layout");
  auto result = image_buffer::allocate (
      full, { color_model::rgb, channel_role::alpha });
  const halide_dimension_t dims[]{
    { full.x, full.width, options.planar ? 1 : channels, 0 },
    { full.y, full.height, options.planar ? full.width : stride, 0 },
    { 0, options.padding ? 3 : channels, options.planar ? int (n) : 1, 0 }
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

image_buffer
transformed (const std::shared_ptr<void> &transform, const image_buffer &rgba)
{
  const auto r = rgba.bounds ();
  auto result = image_buffer::allocate (r, rgba.format (), rgba.grid ());
  cmsDoTransformLineStride (transform.get (), &rgba (r.x, r.y),
                            result.raw ()->host, r.width, r.height,
                            rgba.row_stride () * sizeof (float),
                            result.row_stride () * sizeof (float), 0, 0);
  result.raw ()->set_host_dirty ();
  _bound (result);
  return result;
}

static image_buffer
_to_working (const image_buffer &image, const pinned_asset &source,
             const pinned_asset &target, const decode_admission &admit)
{
  if (source.id () == target.id ())
    return image;
  const auto input = icc::open (source);
  if (cmsGetColorSpace (input.get ()) == cmsSigXYZData)
    return transformed (_transform (input.get (), TYPE_XYZ_FLT | EXTRA_SH (1),
                                    target, TYPE_RGBA_FLT),
                        image);
  if (cmsGetColorSpace (input.get ()) != cmsSigGrayData)
    return transformed (rgb_transform (source, target), image);
  // gray is replicated to RGB on unpack. skip both copies and restore the
  // original alpha.
  const auto result
      = transformed (_transform (input.get (), TYPE_GRAY_FLT | EXTRA_SH (3),
                                 target, TYPE_RGBA_FLT),
                     image);
  if (admit)
    admit (image.raw ()->number_of_elements () * sizeof (float));
  auto rgba = image_buffer::allocate (image.bounds (), image.format ());
  if (dt_hl_restore_alpha_cpu (result.raw (), image.raw (), rgba.raw ()))
    throw std::runtime_error ("cannot restore gray alpha");
  return rgba;
}

image_buffer
orient_samples (image_buffer pixels, int orientation)
{
  if (orientation != 1)
    {
      const grid_map map (pixels.bounds (), orientation);
      auto oriented = image_buffer::allocate (map.bounds (), pixels.format ());
      if (dt_hl_reorient_cpu (pixels.raw (), map.transpose, map.x0, map.y0,
                              map.dx, map.dy, oriented.raw ()))
        throw std::runtime_error ("image orientation failed");
      pixels = std::move (oriented);
    }
  return pixels;
}

static decoded_image
_oriented (source_id id, input_facts f, image_buffer pixels)
{
  pixels = orient_samples (std::move (pixels), f.exif_orientation);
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
  const auto input = icc::open (*chosen);
  if (cmsGetColorSpace (input.get ()) != cmsSigCmykData)
    throw std::invalid_argument ("invalid CMYK profile");
  const auto transform = _transform (input.get (),
                                     bits == 16 ? TYPE_CMYK_16
                                     : inverted ? TYPE_CMYK_8_REV
                                                : TYPE_CMYK_8,
                                     linear_icc (color.working), TYPE_RGB_FLT);
  const auto count = f.full.width * f.full.height;
  f.working = color.working;
  f.samples = color_model::cmyk;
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
  if (!linear_working (color.working)
      || assigned.icc.has_value () != (assigned.type == DT_COLORSPACE_FILE))
    throw std::invalid_argument ("invalid decode profile");
  const bool replaced = assigned.type != DT_COLORSPACE_NONE;
  f.encoding = fallback;
  if (fallback == DT_COLORSPACE_LAB)
    {
      if (replaced)
        throw std::invalid_argument ("Lab samples take no input profile");
      f.samples = color_model::lab;
    }
  const auto type = replaced ? assigned.type : fallback;
  const auto &profile = replaced ? assigned.icc : f.embedded_profile;
  f.working = color.working;
  if (profile && type != DT_COLORSPACE_LAB)
    pixels = _to_working (pixels, *profile, linear_icc (color.working), admit);
  else if (type != color.working)
    {
      const auto m
          = !replaced && f.cicp == DT_COLORSPACE_XYZ
                ? matrix_between (cicp_xyz (), working_profile (color.working))
                : input_to_working (type, color.working);
      auto rgb = image_buffer::allocate (f.full, pixels.format ());
      const auto convert = [&] (auto kernel, auto... args)
        {
          if (kernel (pixels.raw (), m[0], m[1], m[2], m[3], m[4], m[5], m[6],
                      m[7], m[8], args..., rgb.raw ()))
            throw std::runtime_error ("input conversion failed");
        };
      if (type == DT_COLORSPACE_LAB)
        convert (dt_hl_lab_to_rgb_cpu);
      else if (const auto transfer = dt_colorspaces_hdr_transfer (type))
        convert (dt_hl_hdr_to_hdr_cpu, transfer, DT_HDR_NONE);
      else if (linear_input (type))
        convert (dt_hl_primaries_cpu);
      else
        convert (dt_hl_sdr_to_rgb_cpu, type);
      pixels = std::move (rgb);
    }

  return _oriented (source.id (), std::move (f), std::move (pixels));
}

decoded_image
decode_source (const pinned_source &source, decode_quality quality,
               const decode_color &color, const decode_admission &admit)
{
  const auto &codec = select_decoder (source.bytes ());
  auto image = codec.read ({ source, quality, color, admit });
  if (!image.facts.raw ())
    image.facts.assigned = color.assigned;
  else if (image.facts.traits ().color_sensor () && !image.facts.fourth)
    camera_matrices (image.facts);
  if (quality == decode_quality::full)
    image.metadata = read_camera (source.bytes (), &image.facts);
  // a sensor, or a curve of the input profile
  if (const auto *samples = std::get_if<image_buffer> (&image.pixels))
    _bound (*samples);
  return image;
}
}
