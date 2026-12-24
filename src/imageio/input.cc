/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "imageio/input.h"

#include "dt_hl_reorient_cpu.h"
#include "dt_hl_unpack_f32_cpu.h"
#include "dt_hl_unpack_u16_cpu.h"
#include "dt_hl_unpack_u8_cpu.h"

#include <HalideBuffer.h>
#include <lcms2.h>
#include <tiffio.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace dt
{
using icc_handle = std::unique_ptr<void, decltype(&cmsCloseProfile)>;

static pinned_asset _profile(const cmsCIExyY &white, const cmsCIExyYTRIPLE &primaries, cmsToneCurve *curve)
{
  if(!curve) throw std::bad_alloc();
  cmsToneCurve *curves[]{curve, curve, curve};
  const icc_handle icc(cmsCreateRGBProfile(&white, &primaries, curves), cmsCloseProfile);
  cmsFreeToneCurve(curve);
  cmsUInt32Number length = 0;
  if(!icc || !cmsSaveProfileToMem(icc.get(), nullptr, &length))
    throw std::runtime_error("cannot create working profile");
  std::vector<std::uint8_t> bytes(length);
  if(!cmsSaveProfileToMem(icc.get(), bytes.data(), &length))
    throw std::runtime_error("cannot encode working profile");

  // the generated profile's content identity must not depend on wall time.
  // built-ins use 2000-01-01 UTC in the big-endian ICC date field.
  constexpr std::uint8_t epoch[]{7, 208, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0};
  static_assert(sizeof(epoch) == sizeof(cmsDateTimeNumber));
  std::memcpy(bytes.data() + offsetof(cmsICCHeader, date), epoch, sizeof(epoch));
  return pinned_asset(bytes);
}

pinned_asset builtin_icc(dt_colorspaces_color_profile_type_t type)
{
  // primaries and shapers from common/colorspaces.c:55-96,403-482
  constexpr cmsCIExyY d65{.31271, .32902, 1}, d50{.34567, .35850, 1};
  constexpr cmsCIExyYTRIPLE rec709{{.64,.33,1},{.30,.60,1},{.15,.06,1}};
  constexpr cmsCIExyYTRIPLE rec2020{{.708,.292,1},{.17,.797,1},{.131,.046,1}};
  constexpr cmsCIExyYTRIPLE p3{{.68,.32,1},{.265,.69,1},{.15,.06,1}};
  constexpr cmsCIExyYTRIPLE adobe{{.64,.33,1},{.21,.71,1},{.15,.06,1}};
  constexpr cmsCIExyYTRIPLE photo{{.734699,.265301,1},{.159597,.840403,1},{.036598,.000105,1}};
  constexpr double srgb[]{2.4, 1/1.055, .055/1.055, 1/12.92, .04045};
  constexpr double video[]{1/.45, 1/1.099, .099/1.099, 1/4.5, .081};
  const auto curve = [](const double *parameters) { return cmsBuildParametricToneCurve(nullptr, 4, parameters); };
  static const std::pair<dt_colorspaces_color_profile_type_t, pinned_asset> profiles[]{
    {DT_COLORSPACE_LIN_REC709, _profile(d65, rec709, cmsBuildGamma(nullptr, 1))},
    {DT_COLORSPACE_LIN_REC2020, _profile(d65, rec2020, cmsBuildGamma(nullptr, 1))},
    {DT_COLORSPACE_SRGB, _profile(d65, rec709, curve(srgb))},
    {DT_COLORSPACE_SRGB_TRC_REC2020, _profile(d65, rec2020, curve(srgb))},
    {DT_COLORSPACE_DISPLAY_P3, _profile(d65, p3, curve(srgb))},
    {DT_COLORSPACE_REC709, _profile(d65, rec709, curve(video))},
    {DT_COLORSPACE_ADOBERGB, _profile(d65, adobe, cmsBuildGamma(nullptr, 2.19921875))},
    {DT_COLORSPACE_PROPHOTO_RGB, _profile(d50, photo, cmsBuildGamma(nullptr, 1))}
  };
  for(const auto &[id, profile] : profiles)
    if(id == type) return profile;
  throw std::invalid_argument("unsupported built-in ICC profile");
}

pinned_asset linear_icc(dt_colorspaces_color_profile_type_t working)
{
  if(working != DT_COLORSPACE_LIN_REC709 && working != DT_COLORSPACE_LIN_REC2020)
    throw std::invalid_argument("unsupported linear working profile");
  return builtin_icc(working);
}

static image_buffer _to_working(const image_buffer &image, const pinned_asset &source,
                                const pinned_asset &target)
{
  if(source.id() == target.id()) return image;
  auto open = [](const pinned_asset &profile) {
    const auto bytes = profile.bytes();
    icc_handle handle(cmsOpenProfileFromMem(bytes.data(), bytes.size()), cmsCloseProfile);
    if(!handle || cmsGetColorSpace(handle.get()) != cmsSigRgbData)
      throw std::invalid_argument("expected an RGB profile");
    return handle;
  };
  const auto input = open(source), output = open(target);
  const std::unique_ptr<void, decltype(&cmsDeleteTransform)> transform(
      cmsCreateTransform(input.get(), TYPE_RGBA_FLT, output.get(), TYPE_RGBA_FLT,
                         INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_COPY_ALPHA | cmsFLAGS_NOCACHE),
      cmsDeleteTransform);
  if(!transform) throw std::invalid_argument("unsupported input profile transform");
  const auto bounds = image.bounds();
  auto result = image_buffer::allocate(bounds, image.format());
  cmsDoTransform(transform.get(), image.raw()->host, result.raw()->host, bounds.width * bounds.height);
  result.raw()->set_host_dirty();
  return result;
}

struct tiff_input
{
  std::span<const std::uint8_t> bytes;
  toff_t position = 0;
};

static TIFF *_open(tiff_input &stream)
{
  return TIFFClientOpen("pinned source", "rm", &stream,
    [](thandle_t h, void *dst, tmsize_t count) -> tmsize_t {
      auto &s = *static_cast<tiff_input *>(h);
      const auto n = std::min<std::size_t>(count, s.bytes.size() - s.position);
      std::memcpy(dst, s.bytes.data() + s.position, n);
      s.position += n;
      return n;
    },
    [](thandle_t, void *, tmsize_t) -> tmsize_t { return -1; },
    [](thandle_t h, toff_t offset, int origin) -> toff_t {
      auto &s = *static_cast<tiff_input *>(h);
      if(origin == SEEK_CUR) offset += s.position;
      if(origin == SEEK_END) offset += s.bytes.size();
      if(offset > s.bytes.size()) return toff_t(-1);
      return s.position = offset;
    },
    [](thandle_t) { return 0; },
    [](thandle_t h) -> toff_t { return static_cast<tiff_input *>(h)->bytes.size(); },
    nullptr, nullptr);
}

static void _rows(TIFF *file, pixel_rect bounds, void *dst, std::size_t row_bytes)
{
  if(row_bytes != TIFFScanlineSize64(file)) throw std::invalid_argument("invalid TIFF row layout");
  for(int y = 0; y < bounds.height; ++y)
    if(TIFFReadScanline(file, static_cast<std::uint8_t *>(dst) + y * row_bytes, y) < 0)
      throw std::runtime_error("cannot read TIFF scanline");
}

static void _camera(TIFF *file, input_facts &facts)
{
  char *value;
  if(TIFFGetField(file, TIFFTAG_MAKE, &value)) facts.make = value;
  if(TIFFGetField(file, TIFFTAG_MODEL, &value)) facts.model = value;
  if(TIFFGetField(file, TIFFTAG_UNIQUECAMERAMODEL, &value)) facts.model = value;
  TIFFGetField(file, TIFFTAG_BASELINEEXPOSURE, &facts.baseline_exposure);
  if(!std::isfinite(facts.baseline_exposure)) throw std::invalid_argument("invalid camera exposure");
  std::uint16_t n;
  float *coeff;
  if(TIFFGetField(file, TIFFTAG_ASSHOTNEUTRAL, &n, &coeff))
  {
    if(n != 3 || !std::all_of(coeff, coeff + n, [](float v) { return std::isfinite(v) && v > 0; }))
      throw std::invalid_argument("invalid camera white balance");
    std::copy_n(coeff, n, facts.as_shot_neutral.emplace().begin());
  }
  TIFFGetField(file, TIFFTAG_CALIBRATIONILLUMINANT1, &facts.calibration_illuminant);
  if(TIFFGetField(file, TIFFTAG_COLORMATRIX1, &n, &coeff))
  {
    if(n != 9 || !std::all_of(coeff, coeff + n, [](float v) { return std::isfinite(v); }))
      throw std::invalid_argument("invalid camera matrix");
    std::copy_n(coeff, n, facts.xyz_to_camera.emplace().begin());
  }
}

static sample_buffer<std::uint16_t> _bayer(TIFF *file, input_facts &facts)
{
  facts.decoder = image_decoder::bayer;
  std::uint32_t *edges;
  if(TIFFGetField(file, TIFFTAG_ACTIVEAREA, &edges))
  {
    if(edges[0] >= edges[2] || edges[1] >= edges[3] || edges[2] > std::uint32_t(facts.full.height)
       || edges[3] > std::uint32_t(facts.full.width)) throw std::invalid_argument("invalid active area");
    facts.active = {int(edges[1]), int(edges[0]), int(edges[3] - edges[1]), int(edges[2] - edges[0])};
  }

  std::uint16_t *repeat, count, layout = 1;
  std::uint8_t *pattern, *planes;
  TIFFGetField(file, TIFFTAG_CFALAYOUT, &layout);
  if(layout != 1 || !TIFFGetField(file, TIFFTAG_CFAREPEATPATTERNDIM, &repeat)
     || repeat[0] != 2 || repeat[1] != 2 || !TIFFGetField(file, TIFFTAG_CFAPATTERN, &count, &pattern)
     || count != 4) throw std::invalid_argument("expected rectangular Bayer pattern");
  if(TIFFGetField(file, TIFFTAG_CFAPLANECOLOR, &count, &planes)
     && (count != 3 || planes[0] != 0 || planes[1] != 1 || planes[2] != 2))
    throw std::invalid_argument("unsupported CFA planes");

  std::uint32_t *white;
  if(TIFFGetField(file, TIFFTAG_WHITELEVEL, &count, &white))
  {
    if(count != 1 || *white > 65535) throw std::invalid_argument("invalid white level");
    facts.white = *white;
  }
  float zero = 0, *levels = &zero;
  count = 1;
  if(TIFFGetField(file, TIFFTAG_BLACKLEVEL, &count, &levels) && count != 1
     && (count != 4 || !TIFFGetField(file, TIFFTAG_BLACKLEVELREPEATDIM, &repeat)
         || repeat[0] != 2 || repeat[1] != 2))
    throw std::invalid_argument("unsupported black level pattern");

  // DNG specifies both arrays relative to ActiveArea (imageio_dng.c:414-456)
  const int phase = (facts.active.x & 1) + 2 * (facts.active.y & 1);
  for(int i = 0; i < 4; ++i)
  {
    facts.cfa.sites[i] = pattern[i ^ phase];
    facts.black[i] = levels[count == 1 ? 0 : i ^ phase];
    if(!(facts.black[i] >= 0 && facts.black[i] < facts.white))
      throw std::invalid_argument("invalid sensor levels");
  }
  constexpr std::array<bayer_pattern, 4> patterns{{
    {{0, 1, 1, 2}}, {{1, 0, 2, 1}}, {{1, 2, 0, 1}}, {{2, 1, 1, 0}}
  }};
  if(std::ranges::find(patterns, facts.cfa) == patterns.end())
    throw std::invalid_argument("not a Bayer mosaic");

  auto raw = sample_buffer<std::uint16_t>::allocate(facts.full, {color_model::none, channel_role::sensor});
  _rows(file, facts.full, raw.raw()->host, raw.row_stride() * sizeof(std::uint16_t));
  raw.raw()->set_host_dirty();
  return raw;
}

template<typename T>
static void _unpack(TIFF *file, image_buffer &image, int channels, bool srgb, auto kernel)
{
  const auto bounds = image.bounds();
  auto packed = Halide::Runtime::Buffer<T>::make_interleaved(bounds.width, bounds.height, channels);
  _rows(file, bounds, packed.data(), std::size_t(bounds.width) * channels * sizeof(T));
  packed.set_host_dirty();
  if(kernel(packed.raw_buffer(), srgb, image.raw())) throw std::runtime_error("RGB unpack failed");
}

static image_buffer _rgb(TIFF *file, input_facts &facts, int bits, int channels,
                         dt_colorspaces_color_profile_type_t working)
{
  if(channels == 4)
  {
    std::uint16_t count, *types;
    if(!TIFFGetField(file, TIFFTAG_EXTRASAMPLES, &count, &types) || count != 1
       || types[0] != EXTRASAMPLE_UNASSALPHA)
      throw std::invalid_argument("expected straight TIFF alpha");
  }
  const auto target = linear_icc(working);
  facts.working = working;
  std::uint32_t length;
  void *profile;
  if(TIFFGetField(file, TIFFTAG_ICCPROFILE, &length, &profile))
    facts.embedded_profile.emplace(std::span(static_cast<const std::uint8_t *>(profile), length));

  auto image = image_buffer::allocate(facts.full, {color_model::rgb, channel_role::alpha});
  if(bits == 32 && channels == 4)
  {
    _rows(file, facts.full, image.raw()->host, image.row_stride() * sizeof(float));
    image.raw()->set_host_dirty();
  }
  else if(bits == 32) _unpack<float>(file, image, channels, false, dt_hl_unpack_f32_cpu);
  else if(bits == 16) _unpack<std::uint16_t>(file, image, channels, !facts.embedded_profile, dt_hl_unpack_u16_cpu);
  else _unpack<std::uint8_t>(file, image, channels, !facts.embedded_profile, dt_hl_unpack_u8_cpu);

  image = _to_working(image, facts.embedded_profile.value_or(linear_icc(DT_COLORSPACE_LIN_REC709)), target);
  if(facts.exif_orientation == 1) return image;
  const grid_map map(facts.full, facts.exif_orientation);
  auto oriented = image_buffer::allocate(map.bounds(), image.format());
  if(dt_hl_reorient_cpu(image.raw(), map.transpose, map.x0, map.y0, map.dx, map.dy, oriented.raw()))
    throw std::runtime_error("image orientation failed");
  return oriented;
}

decoded_image decode_source(const pinned_source &source, decode_quality quality,
                            dt_colorspaces_color_profile_type_t working, const decode_admission &admit)
{
  tiff_input stream{source.bytes()};
  if(stream.bytes.size() < 8 || (std::memcmp(stream.bytes.data(), "II", 2)
                                  && std::memcmp(stream.bytes.data(), "MM", 2)))
    throw std::invalid_argument("no decoder for this source");
  const std::unique_ptr<TIFF, decltype(&TIFFClose)> handle(_open(stream), TIFFClose);
  auto *file = handle.get();
  if(!file) throw std::invalid_argument("invalid TIFF");
  input_facts facts{};
  facts.quality = quality;
  toff_t exif;
  if(TIFFGetField(file, TIFFTAG_EXIFIFD, &exif))
  {
    if(!TIFFReadEXIFDirectory(file, exif)) throw std::invalid_argument("invalid EXIF directory");
    TIFFGetField(file, EXIFTAG_EXPOSUREBIASVALUE, &facts.camera_bias);
    if(!std::isfinite(facts.camera_bias) || !TIFFSetDirectory(file, 0))
      throw std::invalid_argument("invalid EXIF exposure");
  }
  _camera(file, facts);
  std::uint16_t orientation = 1;
  TIFFGetField(file, TIFFTAG_ORIENTATION, &orientation);
  std::uint32_t subfile = 0;
  TIFFGetField(file, TIFFTAG_SUBFILETYPE, &subfile);
  if(quality == decode_quality::full && (subfile & FILETYPE_REDUCEDIMAGE))
  {
    std::uint16_t count;
    toff_t *offsets;
    if(!TIFFGetField(file, TIFFTAG_SUBIFD, &count, &offsets) || !count
       || !TIFFSetSubDirectory(file, offsets[0]))
      throw std::invalid_argument("missing full image");
    subfile = 0;
    TIFFGetField(file, TIFFTAG_SUBFILETYPE, &subfile);
    TIFFGetField(file, TIFFTAG_ORIENTATION, &orientation);
    _camera(file, facts);
  }

  std::uint32_t width, height;
  if(!TIFFGetField(file, TIFFTAG_IMAGEWIDTH, &width) || !TIFFGetField(file, TIFFTAG_IMAGELENGTH, &height)
     || width > INT_MAX || height > INT_MAX || !width || !height || orientation < 1 || orientation > 8)
    throw std::invalid_argument("invalid image geometry");
  facts.full = facts.active = {0, 0, int(width), int(height)};
  facts.exif_orientation = orientation;
  std::uint16_t photo, channels, bits, format, planar, codec;
  TIFFGetFieldDefaulted(file, TIFFTAG_PLANARCONFIG, &planar);
  TIFFGetFieldDefaulted(file, TIFFTAG_SAMPLEFORMAT, &format);
  TIFFGetFieldDefaulted(file, TIFFTAG_SAMPLESPERPIXEL, &channels);
  TIFFGetFieldDefaulted(file, TIFFTAG_BITSPERSAMPLE, &bits);
  TIFFGetFieldDefaulted(file, TIFFTAG_COMPRESSION, &codec);
  if(TIFFIsTiled(file) || planar != PLANARCONFIG_CONTIG || !TIFFGetField(file, TIFFTAG_PHOTOMETRIC, &photo)
     || !TIFFIsCODECConfigured(codec)) throw std::invalid_argument("unsupported TIFF layout or codec");

  const bool reduced = subfile & FILETYPE_REDUCEDIMAGE;
  if(quality == decode_quality::camera_preview)
  {
    if(!reduced || codec != COMPRESSION_JPEG || bits != 8 || channels != 3)
      throw std::invalid_argument("missing camera preview");
    facts.decoder = image_decoder::camera_jpeg;
  }
  else if(reduced) throw std::invalid_argument("missing full image");
  else if(photo == PHOTOMETRIC_CFA && bits == 16 && channels == 1 && format == SAMPLEFORMAT_UINT)
  {
    if(admit) admit(std::size_t(width) * height * sizeof(std::uint16_t));
    auto raw = _bayer(file, facts);
    return {source.id(), std::move(facts), std::move(raw)};
  }
  else facts.decoder = image_decoder::tiff;

  if(photo == PHOTOMETRIC_YCBCR && codec == COMPRESSION_JPEG
     && TIFFSetField(file, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB)) photo = PHOTOMETRIC_RGB;
  if(photo != PHOTOMETRIC_RGB || (channels != 3 && channels != 4)
     || !((format == SAMPLEFORMAT_IEEEFP && bits == 32)
          || (format == SAMPLEFORMAT_UINT && (bits == 8 || bits == 16))))
    throw std::invalid_argument("unsupported image samples");
  if(admit)
  {
    // the largest overlap is a pair of float RGBA images during conversion or rotation
    const auto pixels = std::size_t(width) * height;
    if(pixels > INT_MAX / (4 * sizeof(float))) throw std::length_error("image exceeds Halide buffer limit");
    std::uint32_t length = 0;
    void *profile;
    TIFFGetField(file, TIFFTAG_ICCPROFILE, &length, &profile);
    admit(2 * pixels * 4 * sizeof(float) + length);
  }
  auto rgb = _rgb(file, facts, bits, channels, working);
  return {source.id(), std::move(facts), std::move(rgb)};
}
}
