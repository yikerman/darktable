/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/decoder.h"
#include "codecs/input.h"
#include "runtime/cache.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <bit>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <jpeglib.h>
#include <png.h>

using namespace dt;
using bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;

// TIFF header and one SHORT value in IFD0: rotate 90 degrees clockwise
static constexpr std::uint8_t exif[]{ 'I', 'I',  42, 0, 8, 0, 0, 0, 1,
                                      0,   0x12, 1,  3, 0, 1, 0, 0, 0,
                                      6,   0,    0,  0, 0, 0, 0, 0 };

static pinned_source
_jpeg ()
{
  jpeg_error_mgr error{};
  jpeg_compress_struct file{};
  file.err = jpeg_std_error (&error);
  jpeg_create_compress (&file);
  unsigned char *data = nullptr;
  unsigned long length = 0;
  jpeg_mem_dest (&file, &data, &length);
  file.image_width = 3;
  file.image_height = 1;
  file.input_components = 3;
  file.in_color_space = JCS_RGB;
  jpeg_set_defaults (&file);
  jpeg_start_compress (&file, true);
  bytes app{ 'E', 'x', 'i', 'f', 0, 0 };
  app.insert (app.end (), std::begin (exif), std::end (exif));
  jpeg_write_marker (&file, JPEG_APP0 + 1, app.data (), app.size ());
  const auto icc = linear_icc (DT_COLORSPACE_LIN_REC709);
  jpeg_write_icc_profile (&file, icc.bytes ().data (), icc.bytes ().size ());
  std::uint8_t gray[]{ 128, 128, 128, 128, 128, 128, 128, 128, 128 };
  JSAMPROW row = gray;
  jpeg_write_scanlines (&file, &row, 1);
  jpeg_finish_compress (&file);
  jpeg_destroy_compress (&file);
  const pinned_source result ({ data, length });
  std::free (data);
  return result;
}

static pinned_source
_png (bool pq)
{
  auto *file = png_create_write_struct (PNG_LIBPNG_VER_STRING, nullptr,
                                        nullptr, nullptr);
  auto *info = png_create_info_struct (file);
  bytes encoded;
  png_set_write_fn (
      file, &encoded,
      [] (png_structp p, png_bytep data, png_size_t n)
        {
          auto &stream = *static_cast<bytes *> (png_get_io_ptr (p));
          stream.insert (stream.end (), data, data + n);
        },
      nullptr);
  png_set_IHDR (file, info, 3, 1, 16, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
                0, 0);
  if (pq)
    png_set_cICP (file, info, 9, 16, 0, 1);
  else
    {
      auto profile = linear_icc (DT_COLORSPACE_LIN_REC709);
      png_set_iCCP (file, info, "linear", 0, profile.bytes ().data (),
                    profile.bytes ().size ());
    }
  auto orientation = std::to_array (exif);
  png_set_eXIf_1 (file, info, orientation.size (), orientation.data ());
  png_write_info (file, info);
  if (std::endian::native == std::endian::little)
    png_set_swap (file);
  std::uint16_t row[]{ 32768, 0, 65535, 16384, 12345, 45678,
                       0,     0, 65535, 65535, 65535, 65535 };
  png_write_row (file, reinterpret_cast<png_bytep> (row));
  png_write_end (file, info);
  png_destroy_write_struct (&file, &info);
  return pinned_source (encoded);
}

static pinned_source
_tiled (const fs::path &path)
{
  {
    auto file = cases::create_tiff (path);
    auto *t = file.get ();
    TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 17);
    TIFFSetField (t, TIFFTAG_IMAGELENGTH, 19);
    TIFFSetField (t, TIFFTAG_TILELENGTH, 16);
    TIFFSetField (t, TIFFTAG_TILEWIDTH, 16);
    TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 16);
    TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 4);
    TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_SEPARATE);
    TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField (t, TIFFTAG_ORIENTATION, ORIENTATION_LEFTBOT);
    std::uint16_t alpha = EXTRASAMPLE_ASSOCALPHA;
    TIFFSetField (t, TIFFTAG_EXTRASAMPLES, 1, &alpha);
    std::array<std::uint16_t, 256> tile{};
    for (int c = 0; c < 4; ++c)
      for (int y : { 0, 16 })
        for (int x : { 0, 16 })
          {
            tile.fill (c == 3                         ? 32768
                       : c == 0 && x == 16 && y == 16 ? 16384
                                                      : 0);
            if (TIFFWriteTile (t, tile.data (), x, y, 0, c) < 0)
              throw std::runtime_error ("tile write failed");
          }
  }
  return pinned_source::read (path).value ();
}

static decoded_image
_single (const fs::path &path, int photo, int format,
         std::array<std::uint16_t, 3> pixel)
{
  {
    const auto file = cases::create_tiff (path);
    auto *t = file.get ();
    TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 1);
    TIFFSetField (t, TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 16);
    TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL,
                  photo == PHOTOMETRIC_MINISWHITE ? 1 : 3);
    TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, format);
    TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField (t, TIFFTAG_PHOTOMETRIC, photo);
    if (TIFFWriteScanline (t, pixel.data (), 0) < 0)
      throw std::runtime_error ("TIFF write failed");
  }
  return decode_source (*pinned_source::read (path), decode_quality::full,
                        DT_COLORSPACE_LIN_REC709);
}

static pinned_source
_raster (std::string_view header, std::initializer_list<std::uint8_t> data)
{
  bytes payload (header.begin (), header.end ());
  payload.insert (payload.end (), data);
  return pinned_source (payload);
}

static bool
_fails (auto call)
{
  try
    {
      call ();
    }
  catch (const std::exception &)
    {
      return true;
    }
  return false;
}

static bool
_near (float value, float expected, float tolerance = .0001f)
{
  return std::abs (value - expected) < tolerance;
}

int
main ()
{
  cases::profile paths;
  const auto jpeg = _jpeg (), png = _png (false), pq = _png (true);
  const auto tile = _tiled (paths.home / "tiles.tif");
  const auto ppm = _raster ("P6\n# odd width\n3 1\n65535\n",
                            { 0x80, 0, 0, 0, 0xff, 0xff, 0, 0, 0, 0, 0, 0,
                              0xff, 0xff, 0xff, 0xff, 0xff, 0xff });
  const auto pfm
      = _raster ("Pf\n1 2\n2.0\n", { 0x40, 0, 0, 0, 0xbf, 0x80, 0, 0 });
  const auto qoi
      = _raster ("qoif", { 0, 0, 0,  3,   0, 0, 0, 1, 4, 1, 255, 128,
                           0, 0, 64, 193, 0, 0, 0, 0, 0, 0, 0,   1 });
  const auto rgbe
      = _raster ("#?RADIANCE\nPRIMARIES=.64 .33 .3 .6 .15 .06 .31271 .32902\n"
                 "FORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 9\n",
                 { 2, 2, 0, 9, 137, 128, 137, 64, 137, 32, 137, 130 });
  const auto rec709 = [] (const pinned_source &file)
    {
      return decode_source (file, decode_quality::full,
                            DT_COLORSPACE_LIN_REC709);
    };
  const auto j = rec709 (jpeg);
  if (j.facts.decoder != image_decoder::jpeg || j.facts.exif_orientation != 6
      || j.rgb ().bounds () != pixel_rect{ 0, 0, 1, 3 }
      || !_near (j.rgb () (0, 2, 0), 128.f / 255)
      || j.facts.embedded_profile->id ()
             != linear_icc (DT_COLORSPACE_LIN_REC709).id ())
    return 1;
  const auto p = rec709 (png);
  if (p.facts.decoder != image_decoder::png || p.facts.exif_orientation != 6
      || !_near (p.rgb () (0, 0, 0), .5f) || !_near (p.rgb () (0, 0, 3), .25f)
      || !_near (p.rgb () (0, 1, 1), 45678.f / 65535, .00001f))
    return 2;
  const auto hdr
      = decode_source (pq, decode_quality::full, DT_COLORSPACE_LIN_REC2020);
  if (hdr.facts.cicp != DT_COLORSPACE_PQ_REC2020
      || !_near (hdr.rgb () (0, 2, 0), 10000.f / 203, .002f))
    return 3;
  const auto t = rec709 (tile);
  if (t.rgb ().bounds () != pixel_rect{ 0, 0, 19, 17 }
      || !_near (t.rgb () (18, 0, 0), .214041f) || t.rgb () (15, 0, 0) != 0
      || !_near (t.rgb () (18, 0, 3), .5f))
    return 4;
  const auto half = _single (paths.home / "half.tif", PHOTOMETRIC_RGB,
                             SAMPLEFORMAT_IEEEFP, { 0x3c00, 0xbc00, 0x4400 });
  if (half.rgb () (0, 0, 0) != 1 || half.rgb () (0, 0, 1) != -1
      || half.rgb () (0, 0, 2) != 4)
    return 5;
  const auto gray = _single (paths.home / "white.tif", PHOTOMETRIC_MINISWHITE,
                             SAMPLEFORMAT_UINT, { 0 });
  if (!_near (gray.rgb () (0, 0, 1), 1))
    return 6;
  const auto lab = _single (paths.home / "Lab.tif", PHOTOMETRIC_ICCLAB,
                            SAMPLEFORMAT_UINT, { 65280, 32768, 32768 });
  if (!_near (lab.rgb () (0, 0, 0), 1, .001f) || lab.rgb () (0, 0, 3) != 1)
    return 7;
  if (!_near (rec709 (ppm).rgb () (0, 0, 0), .21405f))
    return 8;
  const auto floats = rec709 (pfm);
  if (floats.rgb () (0, 0, 0) != -2 || floats.rgb () (0, 1, 2) != 4)
    return 9;
  if (!_near (rec709 (qoi).rgb () (2, 0, 3), 64.f / 255))
    return 10;
  if (!_near (rec709 (rgbe).rgb () (8, 0, 0), 2))
    return 11;
  const auto bitmap = rec709 (_raster ("P4\n3 1\n", { 0xa0 }));
  if (bitmap.rgb () (0, 0, 0) != 0 || !_near (bitmap.rgb () (1, 0, 1), 1))
    return 12;
  const auto pam
      = rec709 (_raster ("P7\nWIDTH 1\nHEIGHT 1\nDEPTH 2\nMAXVAL 255\n"
                         "TUPLTYPE GRAYSCALE_ALPHA\nENDHDR\n",
                         { 35, 10 }));
  if (!_near (pam.rgb () (0, 0, 3), 10.f / 255))
    return 13;
  if (!_near (rec709 (_raster ("P3\n1 1\n9\n9 0 0", {})).rgb () (0, 0, 0), 1))
    return 14;

  const auto pbm = rec709 (_raster ("P1\n3 1\n101", {}));
  if (pbm.rgb () (2, 0, 0) || !_near (pbm.rgb () (1, 0, 1), 1))
    return 18;
  const auto camera = paths.home / "camera.dng";
  cases::write_bayer (camera);
  const auto raw = pinned_source::read (camera).value ();
  auto decoded = decode_source (raw);
  revision_resources resources;
  resources.originals.emplace (raw.id (), raw);
  auto request = capture_request (initial_edit (decoded), resources,
                                  { { 0, 0, 3, 5 } });
  const auto first = make_cache_key (*request, decoded);
  decoded.facts.backend = raw_backend::rawspeed;
  if (make_cache_key (*request, decoded) == first)
    return 19;

  catalog_store store (paths.database);
  edit_events events;
  int count = 0;
  for (const auto &file : { jpeg, png, tile, ppm, pfm, qoi, rgbe })
    {
      const auto b = file.bytes ();
      const pinned_source short_file (b.first (b.size () / 2));
      if (!_fails ([&] { decode_source (short_file); })
          || !_fails (
              [&] { decode_source (file, decode_quality::camera_preview); }))
        return 15;
      bool charged = false;
      if (!_fails (
              [&]
                {
                  decode_source (file, decode_quality::full,
                                 DT_COLORSPACE_LIN_REC709,
                                 [&] (std::size_t bytes)
                                   {
                                     charged = bytes > 0;
                                     throw std::bad_alloc ();
                                   });
                })
          || !charged)
        return 16;

      const auto path = paths.output / (std::to_string (++count) + ".unknown");
      std::ofstream (path, std::ios::binary)
          .write (reinterpret_cast<const char *> (b.data ()), b.size ());
      auto id
          = import_photos (store, events, std::array{ prepare_import (path) })
                .front ();
      auto image = load_revision (store, *find_version (store, id)->head);
      const auto original = decode_source (file);
      auto request = capture_request (image.root, image.resources,
                                      { original.rgb ().bounds () });
      auto evaluated = evaluate_photo (request, original);
      if (original.source != image.root->source
          || evaluated.pixels.bounds () != original.rgb ().bounds ()
          || !std::isfinite (evaluated.pixels (0, 0, 0)))
        return 17;
    }
}
