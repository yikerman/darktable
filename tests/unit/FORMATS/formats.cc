/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "session/edited_export.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <fstream>
#include <jpeglib.h>
#include <png.h>

using namespace dt;
namespace fs = std::filesystem;

static bool
_png (const fs::path &path, int transfer)
{
  std::unique_ptr<FILE, int (*) (FILE *)> f (std::fopen (path.c_str (), "rb"),
                                             std::fclose);
  auto *p = png_create_read_struct (PNG_LIBPNG_VER_STRING, nullptr, nullptr,
                                    nullptr);
  auto *info = png_create_info_struct (p);
  if (setjmp (png_jmpbuf (p)))
    return false;
  png_init_io (p, f.get ());
  png_read_info (p, info);
  png_byte primaries, function, matrix, range;
  const bool hdr = transfer != 13;
  bool valid = png_get_cICP (p, info, &primaries, &function, &matrix, &range)
               && primaries == (hdr ? 9 : 1) && function == transfer
               && matrix == 0 && range == 1
               && png_get_bit_depth (p, info) == (hdr ? 16 : 8)
               && png_get_channels (p, info) == 4;
  png_text *text;
  valid &= png_get_text (p, info, &text, nullptr) == 1
           && std::string_view (text->key) == "Title"
           && std::string_view (text->text) == "snow & sun";
  png_uint_32 length;
  png_byte *icc;
  png_charp name;
  int compression;
  if (png_get_iCCP (p, info, &name, &compression, &icc, &length))
    valid &= !hdr
             && pinned_asset ({ icc, length }).id ()
                    == builtin_icc (DT_COLORSPACE_SRGB).id ();
  else
    valid &= hdr;

  double max_light = 0, mean_light = 0;
  valid &= bool (png_get_cLLI (p, info, &max_light, &mean_light))
           == (function == 16);
  png_byte row[5 * 4 * 2];
  double peak = 0, sum = 0;
  for (int y = 0; y < 3; ++y)
    {
      png_read_row (p, row, nullptr);
      if (!hdr && y == 0)
        valid &= row[12] == 188 && row[15] == 223;
      if (hdr)
        {
          const auto code = [&] (int i)
            { return (row[2 * i] * 256 + row[2 * i + 1]) / 65535.; };
          if (y == 0)
            {
              // 203 nit white through ST 2084 or BT.2100, alpha separately
              valid &= std::abs (code (16)
                                 - (transfer == 16 ? .58068888 : .74987737))
                       < .00004;
              valid &= std::abs (code (15) - .875) < .00001;
            }
          if (transfer == 16)
            for (int x = 0; x < 20; x += 4)
              {
                const double v
                    = std::max ({ code (x), code (x + 1), code (x + 2) });
                const double e = std::pow (v, 32. / 2523);
                const double nits
                    = 10000
                      * std::pow (std::max (e - 3424. / 4096, 0.)
                                      / (2413. / 128 - 2392. / 128 * e),
                                  16384. / 2610);
                peak = std::max (peak, nits);
                sum += nits;
              }
        }
    }
  if (transfer == 16)
    valid &= std::abs (max_light - peak) < .08
             && std::abs (mean_light - sum / 15) < .03;
  png_read_end (p, info);
  png_destroy_read_struct (&p, &info, nullptr);
  return valid;
}

static bool
_jpeg (const fs::path &path)
{
  std::unique_ptr<FILE, int (*) (FILE *)> f (std::fopen (path.c_str (), "rb"),
                                             std::fclose);
  jpeg_decompress_struct image{};
  jpeg_error_mgr error{};
  image.err = jpeg_std_error (&error);
  jpeg_create_decompress (&image);
  jpeg_stdio_src (&image, f.get ());
  jpeg_save_markers (&image, JPEG_APP0 + 1, 65535);
  jpeg_save_markers (&image, JPEG_APP0 + 2, 65535);
  jpeg_read_header (&image, TRUE);
  bool valid = image.image_width == 5 && image.image_height == 3
               && image.num_components == 3
               && image.comp_info[0].h_samp_factor == 1
               && image.comp_info[0].v_samp_factor == 1;
  JOCTET *data = nullptr;
  unsigned size = 0;
  valid &= jpeg_read_icc_profile (&image, &data, &size)
           && pinned_asset ({ data, size }).id ()
                  == builtin_icc (DT_COLORSPACE_SRGB).id ();
  std::free (data);
  bool title = false;
  for (auto m = image.marker_list; m; m = m->next)
    if (m->marker == JPEG_APP0 + 1)
      {
        const std::string_view packet (
            reinterpret_cast<const char *> (m->data), m->data_length);
        title |= packet.find ("snow &amp; sun") != packet.npos;
      }
  jpeg_start_decompress (&image);
  JSAMPLE row[15];
  auto *line = row;
  while (image.output_scanline < image.output_height)
    {
      jpeg_read_scanlines (&image, &line, 1);
      if (image.output_scanline == 1)
        valid &= std::abs (int (row[9]) - 188) < 4;
    }
  jpeg_finish_decompress (&image);
  jpeg_destroy_decompress (&image);
  return valid && title;
}

static bool
_pages (const fs::path &path)
{
  std::unique_ptr<TIFF, decltype (&TIFFClose)> file (
      TIFFOpen (path.c_str (), "r"), TIFFClose);
  auto *t = file.get ();
  std::uint16_t bits, channels, page, pages;
  float row[20];
  if (!t || !TIFFGetField (t, TIFFTAG_BITSPERSAMPLE, &bits) || bits != 32
      || TIFFReadScanline (t, row, 0) < 0 || row[1] != -.25f || row[2] != 2
      || row[3] != .75f)
    return false;
  char *name;
  return TIFFReadDirectory (t)
         && TIFFGetField (t, TIFFTAG_PAGENUMBER, &page, &pages) && page == 1
         && pages == 2 && TIFFGetField (t, TIFFTAG_PAGENAME, &name)
         && std::string_view (name) == "sky"
         && TIFFGetField (t, TIFFTAG_SAMPLESPERPIXEL, &channels)
         && channels == 1 && TIFFReadScanline (t, row, 0) >= 0 && row[0] == .5f
         && row[1] == 0 && !TIFFReadDirectory (t);
}

static bool
_rejected (const pinned_export &job)
{
  const auto before = pinned_source::read (job.output.path);
  try
    {
      validate_export (job);
      return false;
    }
  catch (const std::invalid_argument &)
    {
    }
  const auto result = deliver_file (job);
  const auto after = pinned_source::read (job.output.path);
  return result.status == file_status::failed && !result.content
         && ((!before && !after)
             || (before && after && before->id () == after->id ()));
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto original = paths.home / "chart.tif";
  cases::write_chart (original);
  const auto source = pinned_source::read (original).value ();
  edit image{};
  image.working = DT_COLORSPACE_LIN_REC709;
  image.source = source.id ();
  image.output.type = DT_COLORSPACE_LIN_REC709;
  image.stack
      = { { instance_id{ 1 }, exposure_settings{}, true, mask_id{ 2 } } };
  image.masks
      = { { mask_id{ 2 },
            { instance_id{ 1 },
              threshold{ guide::candidate, channel::red, .25f }, .5f } } };
  const auto edit_value = cases::valid (image);
  revision_resources available;
  available.originals.emplace (source.id (), source);

  auto job = [&] (export_format format, const std::string &name,
                  precision depth, dt_colorspaces_color_profile_type_t profile)
    {
      render_options options{ { 0, 0, 5, 3 } };
      options.depth = depth;
      export_output output{ paths.output / name, format };
      const auto target
          = bind_target ({ profile, "", DT_INTENT_PERCEPTUAL, 0, 1000 });
      return pin_export (edit_value, available, options, output, target);
    };
  auto png = job (export_format::png, "image.png", precision::u8,
                  DT_COLORSPACE_SRGB);
  png.output.metadata["title"] = "snow & sun";
  png.output.compression = 3;
  render_options layer{ { 0, 0, 5, 3 } };
  layer.plane = mask_id{ 2 };
  export_output layered{ paths.output / "layers.tif" };
  layered.mask_name = "sky";
  layered.compression = 7;
  layered.selected_metadata = export_metadata{
    .text = { { "title", "sky over snow" } }, .exif = true, .iptc = true
  };
  auto tiff = pin_export (edit_value, available, layer, layered);
  work_queue queue (2);
  auto first = submit_export (queue, png, deliver_file);
  auto second = submit_export (queue, tiff, deliver_file);
  png.output.metadata.clear ();
  tiff.output.mask_name.reset ();
  queue.drain ();
  if (first->get ().status != file_status::delivered
      || second->get ().status != file_status::delivered)
    return 1;
  if (!_png (png.output.path, 13) || !_pages (layered.path))
    return 2;

  for (bool pq : { true, false })
    {
      const auto name = pq ? "pq.png" : "hlg.png";
      const auto type
          = pq ? DT_COLORSPACE_PQ_REC2020 : DT_COLORSPACE_HLG_REC2020;
      auto hdr = job (export_format::png, name, precision::u16, type);
      hdr.output.metadata["title"] = "snow & sun";
      if (deliver_file (hdr).status != file_status::delivered
          || !_png (hdr.output.path, pq ? 16 : 18))
        return 3;
      auto low = job (export_format::tiff, name, precision::u8, type);
      low.output.collision = collision_policy::replace;
      if (!_rejected (low))
        return 4;
    }
  auto jpeg = job (export_format::jpeg, "photo.jpg", precision::u8,
                   DT_COLORSPACE_SRGB);
  if (!_rejected (jpeg))
    return 5;
  jpeg.output.discard_alpha = true;
  jpeg.output.quality = 100;
  jpeg.output.sampling = jpeg_sampling::yuv444;
  jpeg.output.metadata["title"] = "snow & sun";
  if (deliver_file (jpeg).status != file_status::delivered
      || !_jpeg (jpeg.output.path))
    return 6;
  jpeg.output.quality = 101;
  if (!_rejected (jpeg))
    return 7;

  auto ppm = job (export_format::ppm, "bitmap.ppm", precision::u16,
                  DT_COLORSPACE_REC709);
  auto pfm = job (export_format::pfm, "float.pfm", precision::f32,
                  DT_COLORSPACE_LIN_REC709);
  ppm.output.discard_alpha = pfm.output.discard_alpha = true;
  if (deliver_file (ppm).status != file_status::delivered
      || deliver_file (pfm).status != file_status::delivered)
    return 8;
  std::ifstream integer (ppm.output.path, std::ios::binary),
      real (pfm.output.path, std::ios::binary);
  std::string header;
  std::getline (integer, header);
  if (header != "P6")
    return 9;
  std::getline (integer, header);
  std::getline (integer, header);
  if (header != "65535")
    return 10;
  integer.seekg (3 * 3 * 2, std::ios::cur);
  const int high = integer.get (), low = integer.get ();
  const int gray
      = int (std::round ((1.099 * std::pow (.5, .45) - .099) * 65535));
  if (std::abs (high * 256 + low - gray) > 2)
    return 11;
  std::getline (real, header);
  if (header != "PF")
    return 12;
  std::getline (real, header);
  std::getline (real, header);
  float row[3];
  real.read (reinterpret_cast<char *> (row), sizeof (row));
  if (!real || row[0] != .0625f || row[1] != 0 || row[2] != 0)
    return 13;
  auto copy = job (export_format::copy, "copy.tif", precision::f32,
                   DT_COLORSPACE_LIN_REC709);
  if (deliver_file (copy).status != file_status::delivered
      || pinned_source::read (copy.output.path)->id () != source.id ())
    return 14;

  png.output.mask_name = "missing";
  if (!_rejected (png))
    return 15;
  png.output.mask_name.reset ();
  png.output.metadata["bad"] = "metadata";
  if (!_rejected (png))
    return 16;
  if (!_rejected (job (export_format::png, "fail.png", precision::f32,
                       DT_COLORSPACE_SRGB)))
    return 17;
  if (argc > 1)
    {
      const auto printer = bind_target (
          { DT_COLORSPACE_FILE, "printer.icc", DT_INTENT_PERCEPTUAL, 0, 203 },
          pinned_asset::read (argv[1]));
      render_options options{ { 0, 0, 5, 3 } };
      options.depth = precision::u16;
      options.format = { color_model::cmyk, channel_role::ink };
      auto ink = pin_export (edit_value, available, options,
                             { paths.output / "ink.tif" }, printer);
      if (deliver_file (ink).status != file_status::delivered)
        return 18;
      ink.output.format = export_format::png;
      if (!_rejected (ink))
        return 19;
    }
  png.output.metadata.clear ();
  png.output.compression = 10;
  if (!_rejected (png))
    return 20;
  png.output.compression.reset ();
  png.output.metadata["artist"] = std::string ("name\0tail", 9);
  if (!_rejected (png))
    return 21;
  tiff.output.mask_name = std::string ("bad\0name", 8);
  if (!_rejected (tiff))
    return 24;
  tiff.output.mask_name = "sky";
  tiff.output.format = export_format::png;
  if (supports_masks (export_format::png)
      || supports_masks (export_format::copy) || !_rejected (tiff))
    return 22;
  for (const auto &entry : fs::directory_iterator (paths.output))
    if (entry.path ().filename ().string ().starts_with (".darktable-"))
      return 23;
}
