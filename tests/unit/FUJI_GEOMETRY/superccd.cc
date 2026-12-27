/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/raw.h"
#include "codecs/render_assets.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "session/edited_export.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <exiv2/exiv2.hpp>

using namespace dt;
using cases::check;

#if DT_TEST_RAWSPEED || DT_TEST_LIBRAW
// old RAF directory and uncompressed, numbered samples in either layout
// (rawspeed/parsers/FiffParser.cpp:46-136)
static pinned_source
_raf (bool rows)
{
  const std::string model = "FinePix S6000fd";
  Exiv2::ExifData fields;
  fields["Exif.Image.Make"] = "FUJIFILM";
  fields["Exif.Image.Model"] = model;
  fields["Exif.Image.Orientation"] = std::uint16_t (rows ? 6 : 1);
  Exiv2::Blob exif;
  Exiv2::ExifParser::encode (exif, Exiv2::bigEndian, fields);
  std::vector<std::uint8_t> bytes (4096);
  const auto put = [&] (int offset, std::string_view text)
    { std::ranges::copy (text, bytes.begin () + offset); };
  put (0, "FUJIFILMCCD-RAW ");
  put (16, "0201");
  put (28, model);
  put (60, "0100");
  const auto words = [&] (int offset, std::initializer_list<int> values)
    {
      for (const int value : values)
        {
          bytes[offset++] = value >> 8;
          bytes[offset++] = value;
        }
    };
  const int size = int (exif.size ());
  words (84, { 0, 256, 0, size + 14, 0, 2048, 0, 48, 0, 4096, 0, 15360 });
  words (256, { 0xffd8, 0xffe1, size + 8 });
  put (262, "Exif");
  std::ranges::copy (exif, bytes.begin () + 268);
  words (268 + size, { 0xffd9 });
  words (2048, { 0, 4 });
  words (2052, { 0x100, 4, rows ? 96 : 48, rows ? 80 : 160 });
  words (2060, { 0x121, 4, 48, 160 });
  words (2068, { 0x130, 4, rows ? 0x8000 : 0, 0 });
  words (2076, { 0x2ff0, 16, 500, 500, 500, 500, 500, 500, 500, 500 });
  for (int i = 1; i <= 7680; ++i)
    {
      bytes.push_back (i >> 8);
      bytes.push_back (i);
    }
  return pinned_source (bytes);
}

static void
_layout (const decoded_image &image, bool rows)
{
  const auto &f = image.facts;
  check (f.fuji_rotation_pos == 79);
  check (f.active == pixel_rect{ 0, 0, 128, 127 } && f.full == f.active);
  check (f.cfa.sites == std::array<std::uint8_t, 4>{ 1, 2, 0, 1 });
  const auto &p = image.raw ();
  check (p (0, 79) == 1 && p (127, 47) == 7680);
  check (p (rows ? 79 : 80, 0) == (rows ? 80 : 160));
  check (p (rows ? 48 : 47, 126) == (rows ? 7601 : 7521));
  check (p (0, 0) == 0 && p (127, 126) == 0);
}

#endif

static evaluated_image
_render (const pinned_source &source, const decoded_image &original,
         const edit &image, render_options options, backend device,
         const pinned_asset *raster = nullptr)
{
  revision_resources resources;
  if (raster)
    resources.assets.emplace (raster->id (), *raster);
  resources.originals.emplace (source.id (), source);
  const auto request
      = capture_request (cases::valid (image), resources, options);
  const auto direct = evaluate_photo (request, original);
  tile_stats stats;
  const auto tiled
      = evaluate_tiled (request, original, memory_budget (64 << 20),
                        { 17, 13, false, &stats, device });
  check (!stats.whole_frame && stats.tiles > 1 && !stats.retry_code);
  check (stats.device_tiles == (device == backend::cpu ? 0 : stats.tiles));
  check (cases::same (direct.pixels, tiled.pixels,
                      device == backend::cpu ? .00002f : .0005f));
  if (options.plane)
    check (cases::same (direct.plane.value (), tiled.plane.value ()));
  return direct;
}

static void
_projection (backend device)
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 3 });
  input_facts f{};
  f.decoder = image_decoder::bayer;
  f.full = f.active = { 0, 0, 128, 127 };
  f.cfa = { { 1, 2, 0, 1 } };
  f.white = 16384;
  f.fuji_rotation_pos = 79;
  f.exif_orientation = 6;
  auto mosaic = sample_buffer<std::uint16_t>::allocate (
      f.full, { color_model::none, channel_role::sensor });
  for (int y = 0; y < 127; ++y)
    for (int x = 0; x < 128; ++x)
      mosaic (x, y) = 1 + x + 128 * y;
  decoded_image original{ source.id (), f, mosaic };
  edit image{};
  image.source = source.id ();
  image.input = f.traits ();
  image.stack
      = { { instance_id{ 1 }, rawprepare_settings{ cases::unbalanced } },
          { instance_id{ 2 },
            demosaic_settings{ reconstruction::monochrome } } };
  const pixel_rect upright{ 0, 0, 66, 108 };
  check (photo_bounds (image, original) == upright);
  const auto full = _render (source, original, image, { upright }, device);
  const auto geometry = bind_operation (image.stack[1].params)
                            ->geometry (original_frame (original));

  // EXIF 6 takes the left vertex to the upper right. the sensor's
  // diagonal and antidiagonal have length sqrt(2) per unit step
  for (int x : { 0, 31, 65 })
    for (int y : { 0, 47, 107 })
      {
        const auto p = geometry.reverse ({ double (x), double (y) });
        const auto q = geometry.forward (p);
        check (std::abs (q.x - x) < 1e-9 && std::abs (q.y - y) < 1e-9);
        const double u = (y + 65 - x) * std::sqrt (.5),
                     v = 79 + (65 - x - y) * std::sqrt (.5);
        check (std::abs (p.x - u) < 1e-9 && std::abs (p.y - v) < 1e-9);
        check (std::abs (full.pixels (x, y) - (1 + u + 128 * v) / f.white)
               < .00001);
      }

  const mask_id spot{ 1 };
  const instance_id producer{ 3 };
  auto mask_pixels = image_buffer::allocate (
      upright, { color_model::none, channel_role::coverage });
  for (int y = 0; y < upright.height; ++y)
    for (int x = 0; x < upright.width; ++x)
      mask_pixels (x, y) = float (x == 31 && y == 47);
  const auto raster = encode_raster (mask_pixels);
  auto saved = image;
  saved.stack.push_back ({ producer, exposure_settings{ 1 }, true, spot });
  saved.masks.emplace (spot, mask{ producer, raster.id () });
  for (const auto filter : { pixel_filter::bilinear, pixel_filter::bicubic,
                             pixel_filter::lanczos2 })
    {
      render_options replay{ .region = {},
                             .plane = spot,
                             .filters = { .warp = filter } };
      replay.region = photo_bounds (saved, original, replay);
      const auto result
          = _render (source, original, saved, replay, device, &raster);
      check (result.pixels.bounds () == upright
             && cases::same (*result.plane, mask_pixels, 0));
    }

  crop_settings crop;
  crop.set_area (upright, { 7, 11, 47, 78 });
  const mask_point center{ 31.5f / 66, 47.5f / 108 };
  image.stack.push_back ({ producer, exposure_settings{ 1 }, true, spot });
  image.stack.push_back ({ instance_id{ 4 }, crop });
  image.masks.emplace (spot, mask{ producer, ellipse{ center, .04f, .08f } });
  const edit_projection map (image, producer, photo_frame (original));
  const auto screen = map.forward (center);
  check (std::abs (screen.x - 24) < 1e-5 && std::abs (screen.y - 36) < 1e-5);
  check (map.normalize ({ 24, 36 }) == center);
  render_options options{ { 0, 0, 47, 78 } };
  options.plane = spot;
  const auto cut = _render (source, original, image, options, device);
  check ((*cut.plane) (24, 36) == 1 && (*cut.plane) (28, 36) == 0);
  check (std::abs (cut.pixels (24, 36) - 2 * full.pixels (31, 47)) < .00001f);
  check (std::abs (cut.pixels (28, 36) - full.pixels (35, 47)) < .00001f);

  original.facts.fuji_rotation_pos = 0;
  image.stack.resize (2);
  image.masks.clear ();
  const auto regular
      = _render (source, original, image, { { 0, 0, 127, 128 } }, device);
  check (std::abs (regular.pixels (31, 47) - mosaic (47, 95) / f.white)
         < .00001f);
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _projection (device);
#if DT_TEST_RAWSPEED || DT_TEST_LIBRAW
  for (bool rows : { false, true })
    {
      const auto file = _raf (rows);
#if DT_TEST_LIBRAW
      input_facts facts{};
      facts.decoder = image_decoder::bayer;
      _layout (decode_libraw ({ file, {}, {}, {} }, facts), rows);
#endif
      const auto image = decode_source (file);
      _layout (image, rows);
      check (image.facts.exif_orientation == (rows ? 6 : 1));
      const pixel_rect bounds
          = rows ? pixel_rect{ 0, 0, 66, 108 } : pixel_rect{ 0, 0, 108, 66 };
      const auto initial = initial_edit (image);
      check (photo_bounds (*initial, image) == bounds);
      _render (file, image, *initial, { bounds }, device);
      revision_resources available;
      available.originals.emplace (file.id (), file);
      const auto path
          = paths.output / (rows ? "portrait.tif" : "landscape.tif");
      const auto job = pin_export (initial, available, { bounds }, { path });
      check (deliver_file (job).status == file_status::delivered);
      const auto exported
          = decode_source (pinned_source::read (path).value ());
      check (exported.rgb ().bounds () == bounds
             && exported.facts.exif_orientation == 1);
    }
#endif
}
