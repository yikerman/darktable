/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/dng.h"
#include "codecs/decoders/raw.h"
#include "codecs/dng_profile.h"
#include "dt_hl_unpack_f16_plane_cpu.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <exiv2/exiv2.hpp>
#include <glib.h>
#include <stdexcept>
#include <tiffio.h>
#include <vector>

namespace dt
{
// DNG 1.7.1, PhotometricInterpretation
constexpr std::uint16_t linear_raw = 34892;

struct tiff_input
{
  std::span<const std::uint8_t> bytes;
  toff_t position = 0;
};

static TIFF *
_open (tiff_input &stream)
{
  return TIFFClientOpen (
      "pinned source", "rm", &stream,
      [] (thandle_t h, void *dst, tmsize_t count) -> tmsize_t
        {
          auto &s = *static_cast<tiff_input *> (h);
          if (count < 0)
            return -1;
          const auto n
              = std::min<std::size_t> (count, s.bytes.size () - s.position);
          std::memcpy (dst, s.bytes.data () + s.position, n);
          s.position += n;
          return n;
        },
      [] (thandle_t, void *, tmsize_t) -> tmsize_t { return -1; },
      [] (thandle_t h, toff_t offset, int origin) -> toff_t
        {
          auto &s = *static_cast<tiff_input *> (h);
          if (origin == SEEK_CUR)
            offset += s.position;
          if (origin == SEEK_END)
            offset += s.bytes.size ();
          if (offset > s.bytes.size ())
            return toff_t (-1);
          return s.position = offset;
        },
      [] (thandle_t) { return 0; }, [] (thandle_t h) -> toff_t
        { return static_cast<tiff_input *> (h)->bytes.size (); }, nullptr,
      nullptr);
}

static std::size_t
_tile_bytes (TIFF *file)
{
  if (!TIFFIsTiled (file))
    return 0;
  const auto bytes = TIFFTileSize64 (file);
  if (!bytes || bytes > INT_MAX)
    throw std::length_error ("invalid TIFF tile size");
  return bytes;
}

static void
_rows (TIFF *file, pixel_rect bounds, void *dst, std::size_t pixel_bytes,
       int planes = 1)
{
  const std::size_t stride = std::size_t (bounds.width) * pixel_bytes;
  if (stride != TIFFScanlineSize64 (file))
    throw std::invalid_argument ("invalid TIFF row layout");
  auto *target = static_cast<std::uint8_t *> (dst);
  if (!TIFFIsTiled (file))
    {
      for (int i = 0; i < planes; ++i)
        for (int y = 0; y < bounds.height; ++y, target += stride)
          if (TIFFReadScanline (file, target, y, i) < 0)
            throw std::invalid_argument ("cannot read TIFF scanline");
      return;
    }

  std::uint32_t w, h;
  if (!TIFFGetField (file, TIFFTAG_TILEWIDTH, &w)
      || !TIFFGetField (file, TIFFTAG_TILELENGTH, &h) || !w || !h
      || std::size_t (w) * pixel_bytes != TIFFTileRowSize64 (file))
    throw std::invalid_argument ("invalid TIFF tile layout");
  const auto width = std::uint32_t (bounds.width),
             height = std::uint32_t (bounds.height);
  std::vector<std::uint8_t> tile (_tile_bytes (file));
  const auto step = w * pixel_bytes;
  if (tile.size () / step != h)
    throw std::invalid_argument ("invalid TIFF tile height");
  for (int i = 0; i < planes; ++i, target += stride * height)
    for (std::uint32_t y = 0; y < height; y += h)
      for (std::uint32_t x = 0; x < width; x += w)
        {
          if (TIFFReadTile (file, tile.data (), x, y, 0, i)
              != tmsize_t (tile.size ()))
            throw std::invalid_argument ("incomplete TIFF tile");
          const auto row = std::size_t (std::min (w, width - x)) * pixel_bytes;
          for (std::uint32_t j = 0; j < std::min (h, height - y); ++j)
            std::memcpy (target + (y + j) * stride + x * pixel_bytes,
                         tile.data () + j * step, row);
        }
}

static void
_camera (TIFF *file, input_facts &facts)
{
  char *value;
  if (TIFFGetField (file, TIFFTAG_MAKE, &value))
    facts.make = value;
  if (TIFFGetField (file, TIFFTAG_MODEL, &value))
    facts.model = value;
  if (TIFFGetField (file, TIFFTAG_UNIQUECAMERAMODEL, &value)
      && !canonical_camera (facts))
    {
      // LibRaw removes a repeated manufacturer (metadata/identify.cpp:983).
      // preserve an independent UniqueCameraModel when the names differ
      const std::string_view unique = value;
      const auto n = facts.make.size ();
      if (n && unique.size () > n + 1 && unique[n] == ' '
          && !g_ascii_strncasecmp (value, facts.make.c_str (), n)
          && (unique == facts.model || unique.substr (n + 1) == facts.model))
        {
          facts.make = unique.substr (0, n);
          facts.model = unique.substr (n + 1);
        }
      else
        facts.model = unique;
    }
  TIFFGetField (file, TIFFTAG_BASELINEEXPOSURE, &facts.baseline_exposure);
  if (!std::isfinite (facts.baseline_exposure))
    throw std::invalid_argument ("invalid camera exposure");
  std::uint16_t n;
  float *coeff;
  // one color plane has no meaningful calibration
  if (TIFFGetField (file, TIFFTAG_ASSHOTNEUTRAL, &n, &coeff) && n != 1)
    {
      if ((n != 3 && n != 4)
          || !std::all_of (coeff, coeff + n, [] (float v)
                             { return std::isfinite (v) && v > 0; }))
        throw std::invalid_argument ("invalid camera white balance");
      std::copy_n (coeff, 3, facts.as_shot_neutral.emplace ().begin ());
      if (n == 4)
        {
          if (!facts.fourth)
            facts.fourth.emplace ();
          facts.fourth->neutral = coeff[3];
        }
    }
  if (TIFFGetField (file, TIFFTAG_COLORMATRIX1, &n, &coeff) && n != 3)
    {
      if ((n != 9 && n != 12)
          || !std::all_of (coeff, coeff + n,
                           [] (float v) { return std::isfinite (v); }))
        throw std::invalid_argument ("invalid camera matrix");
      std::copy_n (coeff, 9, facts.xyz_to_camera.emplace ().begin ());
      if (n == 12)
        {
          if (!facts.fourth)
            facts.fourth.emplace ();
          std::copy_n (coeff + 9, 3, facts.fourth->xyz.begin ());
        }
    }
}

static void
_pattern (TIFF *file, input_facts &facts, int phase)
{
  std::uint16_t *repeat, count, layout = 1;
  std::uint8_t *pattern, *planes;
  TIFFGetField (file, TIFFTAG_CFALAYOUT, &layout);
  if (layout != 1 || !TIFFGetField (file, TIFFTAG_CFAREPEATPATTERNDIM, &repeat)
      || repeat[0] != repeat[1] || (repeat[0] != 2 && repeat[0] != 6)
      || !TIFFGetField (file, TIFFTAG_CFAPATTERN, &count, &pattern)
      || count != repeat[0] * repeat[1])
    throw std::invalid_argument ("unsupported rectangular sensor pattern");
  if (repeat[0] == 6)
    {
      facts.decoder = image_decoder::xtrans;
      auto &sites = facts.xtrans.emplace ();
      for (int i = 0; i < 36; ++i)
        sites[(facts.active.y + i / 6) % 6 * 6 + (facts.active.x + i % 6) % 6]
            = pattern[i];
    }
  else
    for (int i = 0; i < 4; ++i)
      facts.cfa.sites[i] = pattern[i ^ phase];

  const bool listed
      = TIFFGetField (file, TIFFTAG_CFAPLANECOLOR, &count, &planes);
  if (facts.fourth)
    {
      // matrix rows and neutrals follow the plane order, the pattern names
      // filter colors
      if (!listed || count != 4)
        throw std::invalid_argument ("unsupported CFA planes");
      for (auto &site : facts.cfa.sites)
        site = std::uint8_t (std::find (planes, planes + 4, site) - planes);
    }
  else if (listed
           && (count != 3 || planes[0] != 0 || planes[1] != 1
               || planes[2] != 2))
    throw std::invalid_argument ("unsupported CFA planes");
}

static decltype (decoded_image::pixels)
_sensor (TIFF *file, input_facts &facts, bool color, bool floating, int bits,
         const decode_admission &admit, int channels, bool planar)
{
  facts.floating_raw = floating;
  const bool linear = channels == 3;
  facts.decoder = linear  ? image_decoder::linear_raw
                  : color ? image_decoder::bayer
                          : image_decoder::monochrome;
  std::uint32_t *edges;
  if (TIFFGetField (file, TIFFTAG_ACTIVEAREA, &edges))
    {
      if (edges[0] >= edges[2] || edges[1] >= edges[3]
          || edges[2] > std::uint32_t (facts.full.height)
          || edges[3] > std::uint32_t (facts.full.width))
        throw std::invalid_argument ("invalid active area");
      facts.active = { int (edges[1]), int (edges[0]),
                       int (edges[3] - edges[1]), int (edges[2] - edges[0]) };
    }
  // DNG specifies the CFA and black arrays relative to ActiveArea
  // (imageio_dng.c:414-456)
  const int phase = (facts.active.x & 1) + 2 * (facts.active.y & 1);
  if (color)
    _pattern (file, facts, phase);

  std::uint16_t *repeat, count;
  std::uint32_t *white;
  if (floating)
    facts.white = 1;
  if (TIFFGetField (file, TIFFTAG_WHITELEVEL, &count, &white))
    {
      if ((count != 1
           && !(linear && count == 3 && white[0] == white[1]
                && white[1] == white[2]))
          || (!floating && *white > 65535))
        throw std::invalid_argument ("invalid white level");
      facts.white = *white;
    }
  float zero = 0, *levels = &zero;
  count = 1;
  TIFFGetField (file, TIFFTAG_BLACKLEVEL, &count, &levels);
  if (linear)
    {
      if (facts.fourth || (count != 1 && count != 3))
        throw std::invalid_argument ("unsupported linear sensor layout");
      for (int i = 0; i < 3; ++i)
        facts.black[i] = levels[count == 1 ? 0 : i];
      set_linear_black (facts);
      validate_mosaic (facts);
      const auto samples = std::size_t (facts.full.width) * facts.full.height;
      if (samples > INT_MAX / (4 * sizeof (float)))
        throw std::length_error ("linear sensor too large");
      if (admit)
        admit (samples * (4 * sizeof (float) + channels * (bits / 8))
               + _tile_bytes (file));
      const auto read = [&]<typename T> (T)
        {
          std::vector<T> data (samples * channels);
          _rows (file, facts.full, data.data (),
                 sizeof (T) * (planar ? 1 : channels), planar ? channels : 1);
          return unpack_samples<T> (
              facts.full, data, channels, 1.f,
              { .planar = planar, .half = floating && bits == 16 });
        };
      return bits == 32 ? read (0.f) : read (std::uint16_t{});
    }
  if (count != 1
      && (count != 4
          || !TIFFGetField (file, TIFFTAG_BLACKLEVELREPEATDIM, &repeat)
          || repeat[0] != 2 || repeat[1] != 2))
    throw std::invalid_argument ("unsupported black level pattern");
  for (int i = 0; i < 4; ++i)
    facts.black[i] = levels[count == 1 ? 0 : i ^ phase];
  validate_mosaic (facts);

  constexpr sample_format sensor{ color_model::none, channel_role::sensor };
  const auto samples = std::size_t (facts.full.width) * facts.full.height;
  if (admit)
    admit (samples * (floating ? sizeof (float) : 0)
           + samples * (bits == 16 ? 2 : 0) + _tile_bytes (file));
  const auto read = [&]<typename T> (T)
    {
      auto plane = sample_buffer<T>::allocate (facts.full, sensor);
      _rows (file, facts.full, plane.raw ()->host, sizeof (T));
      plane.raw ()->set_host_dirty ();
      return plane;
    };
  if (bits == 32)
    return read (0.f);
  auto codes = read (std::uint16_t{});
  if (!floating)
    return codes;
  auto plane = image_buffer::allocate (facts.full, sensor);
  if (dt_hl_unpack_f16_plane_cpu (codes.raw (), plane.raw ()))
    throw std::runtime_error ("sample unpack failed");
  return plane;
}

template <typename T>
static decoded_image
_samples (const decode_context &ctx, TIFF *file, input_facts facts,
          int channels, std::uint16_t photo, bool planar, bool floating)
{
  const auto bounds = facts.full;
  const bool ink = photo == PHOTOMETRIC_SEPARATED;
  const bool gray
      = photo == PHOTOMETRIC_MINISBLACK || photo == PHOTOMETRIC_MINISWHITE;
  const bool lab = photo == PHOTOMETRIC_CIELAB || photo == PHOTOMETRIC_ICCLAB;
  if (ink)
    {
      std::uint16_t set;
      TIFFGetFieldDefaulted (file, TIFFTAG_INKSET, &set);
      if (set != INKSET_CMYK || planar || channels != 4 || floating)
        throw std::invalid_argument ("unsupported TIFF separations");
    }
  else if ((!gray && !lab && photo != PHOTOMETRIC_RGB) || (lab && floating)
           || (gray ? channels != 1 && channels != 2
                    : channels != 3 && channels != 4))
    throw std::invalid_argument ("unsupported TIFF channels");

  bool associated = false;
  if (!ink && (channels == 2 || channels == 4))
    {
      std::uint16_t count, *types;
      if (!TIFFGetField (file, TIFFTAG_EXTRASAMPLES, &count, &types)
          || count != 1
          || (types[0] != EXTRASAMPLE_UNASSALPHA
              && types[0] != EXTRASAMPLE_ASSOCALPHA))
        throw std::invalid_argument ("unknown TIFF alpha type");
      associated = types[0] == EXTRASAMPLE_ASSOCALPHA;
    }
  if constexpr (std::is_same_v<T, float>)
    {
      if (channels == 4 && !associated && !planar)
        {
          auto result = image_buffer::allocate (
              bounds, { color_model::rgb, channel_role::alpha });
          _rows (file, bounds, result.raw ()->host, 4 * sizeof (float));
          result.raw ()->set_host_dirty ();
          return ctx.finish_rgb (std::move (facts), std::move (result));
        }
    }
  std::vector<T> data (std::size_t (bounds.width) * bounds.height * channels);
  _rows (file, bounds, data.data (), sizeof (T) * (planar ? 1 : channels),
         planar ? channels : 1);
  if (ink)
    return ctx.finish_cmyk (std::move (facts), data.data (), sizeof (T) * 8,
                            false);
  const auto mode = lab ? (photo == PHOTOMETRIC_CIELAB ? lab_encoding::cie
                                                       : lab_encoding::icc)
                        : lab_encoding::none;
  auto pixels = unpack_samples<T> (
      bounds, data, channels,
      floating ? 1.f : 1.f / std::numeric_limits<T>::max (),
      { .premultiplied = associated,
        .invert_gray = photo == PHOTOMETRIC_MINISWHITE,
        .planar = planar,
        .half = floating && sizeof (T) == 2,
        .lab = mode });
  return ctx.finish_rgb (std::move (facts), std::move (pixels),
                         lab        ? DT_COLORSPACE_LAB
                         : floating ? DT_COLORSPACE_LIN_REC709
                                    : DT_COLORSPACE_SRGB);
}

static bool
_matches (encoded_bytes b)
{
  return b.size () >= 4
         && (!std::memcmp (b.data (), "II*\0", 4)
             || !std::memcmp (b.data (), "MM\0*", 4)
             || !std::memcmp (b.data (), "II+\0", 4)
             || !std::memcmp (b.data (), "MM\0+", 4));
}

static decoded_image
_read (const decode_context &ctx)
{
  tiff_input stream{ ctx.bytes () };
  const std::unique_ptr<TIFF, decltype (&TIFFClose)> handle (_open (stream),
                                                             TIFFClose);
  auto *file = handle.get ();
  if (!file)
    throw std::invalid_argument ("invalid TIFF");
  input_facts facts{};
  facts.quality = ctx.quality;
  toff_t exif;
  if (TIFFGetField (file, TIFFTAG_EXIFIFD, &exif))
    {
      if (!TIFFReadEXIFDirectory (file, exif))
        throw std::invalid_argument ("invalid EXIF directory");
      TIFFGetField (file, EXIFTAG_EXPOSUREBIASVALUE, &facts.camera_bias);
      std::uint16_t count = 0, *iso = nullptr;
      if (TIFFGetField (file, EXIFTAG_ISOSPEEDRATINGS, &count, &iso) && count)
        facts.iso = iso[0];
      if (!std::isfinite (facts.camera_bias) || !TIFFSetDirectory (file, 0))
        throw std::invalid_argument ("invalid EXIF exposure");
    }
  _camera (file, facts);
  std::uint16_t orientation = 1;
  TIFFGetField (file, TIFFTAG_ORIENTATION, &orientation);
  std::uint32_t subfile = 0;
  TIFFGetField (file, TIFFTAG_SUBFILETYPE, &subfile);
  if (ctx.quality == decode_quality::full && (subfile & FILETYPE_REDUCEDIMAGE))
    {
      std::uint16_t count;
      toff_t *offsets;
      if (!TIFFGetField (file, TIFFTAG_SUBIFD, &count, &offsets) || !count)
        throw std::invalid_argument ("missing full image");
      const std::vector<toff_t> children (offsets, offsets + count);
      for (auto child : children)
        {
          if (!TIFFSetSubDirectory (file, child))
            throw std::invalid_argument ("invalid TIFF subimage");
          subfile = 0;
          TIFFGetField (file, TIFFTAG_SUBFILETYPE, &subfile);
          if (!(subfile & FILETYPE_REDUCEDIMAGE))
            break;
        }
      TIFFGetField (file, TIFFTAG_ORIENTATION, &orientation);
      _camera (file, facts);
    }

  std::uint32_t width, height;
  if (!TIFFGetField (file, TIFFTAG_IMAGEWIDTH, &width)
      || !TIFFGetField (file, TIFFTAG_IMAGELENGTH, &height) || width > INT_MAX
      || height > INT_MAX || !width || !height || orientation < 1
      || orientation > 8)
    throw std::invalid_argument ("invalid image geometry");
  facts.full = facts.active = { 0, 0, int (width), int (height) };
  facts.exif_orientation = orientation;
  std::uint16_t photo, channels, bits, format, planar, codec;
  TIFFGetFieldDefaulted (file, TIFFTAG_PLANARCONFIG, &planar);
  TIFFGetFieldDefaulted (file, TIFFTAG_SAMPLEFORMAT, &format);
  TIFFGetFieldDefaulted (file, TIFFTAG_SAMPLESPERPIXEL, &channels);
  TIFFGetFieldDefaulted (file, TIFFTAG_BITSPERSAMPLE, &bits);
  TIFFGetFieldDefaulted (file, TIFFTAG_COMPRESSION, &codec);
  if ((planar != PLANARCONFIG_CONTIG && planar != PLANARCONFIG_SEPARATE)
      || !TIFFGetField (file, TIFFTAG_PHOTOMETRIC, &photo)
      || !TIFFIsCODECConfigured (codec))
    throw std::invalid_argument ("unsupported TIFF layout or codec");

  const bool reduced = subfile & FILETYPE_REDUCEDIMAGE;
  if (ctx.quality == decode_quality::camera_preview)
    {
      if (!reduced || codec != COMPRESSION_JPEG || bits != 8 || channels != 3)
        throw std::invalid_argument ("missing camera preview");
      facts.decoder = image_decoder::camera_jpeg;
    }
  else if (reduced)
    throw std::invalid_argument ("missing full image");
  else if (((photo == PHOTOMETRIC_CFA && channels == 1)
            || (photo == linear_raw && (channels == 1 || channels == 3)))
           && (format == SAMPLEFORMAT_IEEEFP
                   ? bits == 16 || bits == 32
                   : format == SAMPLEFORMAT_UINT && bits == 16))
    {
      auto raw = _sensor (file, facts, photo == PHOTOMETRIC_CFA,
                          format == SAMPLEFORMAT_IEEEFP, bits, ctx.admit,
                          channels, planar == PLANARCONFIG_SEPARATE);
      if (facts.traits ().color_sensor () && !facts.fourth)
        {
          const auto bytes = ctx.bytes ();
          const auto tags
              = Exiv2::ImageFactory::open (bytes.data (), bytes.size ());
          tags->readMetadata ();
          read_calibration (facts, *tags);
        }
      std::uint32_t size = 0;
      std::uint8_t *data = nullptr;
      if (photo == PHOTOMETRIC_CFA
          && TIFFGetField (file, TIFFTAG_OPCODELIST2, &size, &data))
        read_gain_maps (facts, { data, size }, ctx.admit, gain_stage::sensor);
      if (TIFFGetField (file, TIFFTAG_OPCODELIST3, &size, &data))
        read_post_gain (facts, { data, size }, ctx.admit);
      return { ctx.source.id (), std::move (facts), std::move (raw) };
    }
  else
    facts.decoder = image_decoder::tiff;

  if (photo == PHOTOMETRIC_YCBCR && codec == COMPRESSION_JPEG
      && TIFFSetField (file, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB))
    photo = PHOTOMETRIC_RGB;
  if (format == SAMPLEFORMAT_VOID)
    format = SAMPLEFORMAT_UINT;
  const bool floating = format == SAMPLEFORMAT_IEEEFP;
  const bool separate = planar == PLANARCONFIG_SEPARATE;
  if (!(floating ? bits == 32 || bits == 16
                 : format == SAMPLEFORMAT_UINT && (bits == 8 || bits == 16))
      || channels > 4)
    throw std::invalid_argument ("unsupported TIFF sample format");

  std::uint32_t length = 0;
  void *profile = nullptr;
  TIFFGetField (file, TIFFTAG_ICCPROFILE, &length, &profile);
  const auto packed = std::size_t (width) * height * channels * (bits / 8);
  ctx.admit_rgb (facts.full, _tile_bytes (file) + length + packed);
  if (profile)
    facts.embedded_profile.emplace (
        encoded_bytes{ static_cast<const std::uint8_t *> (profile), length });
  if (bits == 8)
    return _samples<std::uint8_t> (ctx, file, std::move (facts), channels,
                                   photo, separate, floating);
  if (bits == 16)
    return _samples<std::uint16_t> (ctx, file, std::move (facts), channels,
                                    photo, separate, floating);
  return _samples<float> (ctx, file, std::move (facts), channels, photo,
                          separate, floating);
}

extern const decoder tiff_decoder{ _matches, _read };
}
