/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/ashift/fit.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "ops/scalepixels/settings.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/render.h"

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
constexpr pixel_rect source{ 0, 0, 240, 160 };

pixel_point
_display (int exif, pixel_rect frame, pixel_point p)
{
  const auto [x, y] = p;
  const double r = frame.width - 1 - x, b = frame.height - 1 - y;
  const std::array<pixel_point, 8> positions{ { { x, y },
                                                { r, y },
                                                { r, b },
                                                { x, b },
                                                { y, x },
                                                { b, x },
                                                { b, r },
                                                { y, r } } };
  return positions.at (exif - 1);
}

pixel_rect
_bounds (int exif, pixel_rect b)
{
  return exif < 5 ? b : pixel_rect{ 0, 0, b.height, b.width };
}

void
_near (pixel_point actual, pixel_point wanted, double tolerance = 1e-6,
       std::source_location at = std::source_location::current ())
{
  if (std::hypot (actual.x - wanted.x, actual.y - wanted.y) >= tolerance)
    std::fprintf (stderr, "(%f,%f) expected (%f,%f)\n", actual.x, actual.y,
                  wanted.x, wanted.y);
  check (std::hypot (actual.x - wanted.x, actual.y - wanted.y) < tolerance,
         at);
}

void
_landmarks (int exif)
{
  const auto oriented = _bounds (exif, source);
  input_facts facts{};
  facts.exif_orientation = exif;
  const operation_frame input{ { -7, 11, oriented.width, oriented.height },
                               1,
                               &facts };
  for (bool vertical : { true, false })
    for (bool crop : { false, true })
      {
        ashift_settings settings{ .cropmode = ashift_crop::off };
        (vertical ? settings.lensshift_v : settings.lensshift_h) = .5f;
        if (crop)
          {
            settings.cl = .125f;
            settings.cr = .75f;
            settings.ct = .25f;
            settings.cb = .875f;
          }
        const auto change
            = present (bind_operation (settings)).geometry (input);
        const pixel_rect full = vertical ? pixel_rect{ 0, 0, 298, 160 }
                                         : pixel_rect{ 0, 0, 240, 198 };
        // the crop scales the projected span before rounding to samples
        const pixel_rect output = !crop      ? full
                                  : vertical ? pixel_rect{ 0, 0, 186, 100 }
                                             : pixel_rect{ 0, 0, 150, 124 };
        check (pixel_rect (change.bounds) == _bounds (exif, output));
        for (const pixel_point p : { pixel_point{ 66, 45 }, { 175, 116 } })
          {
            // a single shift multiplies the leading edge by 2k/(1+k)
            // and narrows each subsequent row by the perspective divisor
            const double k = std::exp (.5), f = 2 * k / (1 + k);
            const double y = vertical ? p.y : p.x, x = vertical ? p.x : p.y;
            const double z = 1 + (k - 1) * y / (vertical ? 160 : 240);
            const double half = vertical ? 120 : 80;
            const double across = f * (half + (x - half) / z);
            const double along = k * y / z;
            pixel_point q = vertical ? pixel_point{ across, along }
                                     : pixel_point{ along, across };
            if (crop)
              {
                q.x -= output.width / 5.;
                q.y -= output.height * 2. / 5;
              }
            const auto [u, v] = _display (exif, source, p);
            const point_in<space::input> start{ u - 7, v + 11 };
            const auto end = _display (exif, output, q);
            _near (change.forward (start), end);
            _near (change.reverse (tag<space::output> (end)), start);
          }
      }
}

void
_fit (int exif)
{
  const auto b = _bounds (exif, source);
  const ashift_settings p{};
  const auto axes = p.axes (b, exif);
  // these two edges are vertical after a shift of log(2)
  std::vector<ashift_guide> guides;
  for (float slope : { -.125f, .125f })
    {
      const auto point = [&] (double y)
        {
          const auto q
              = _display (exif, { 0, 0, 1, 1 }, { slope * (1 + y), y - .5 });
          return mask_point{ float (q.x + .5), float (q.y + .5) };
        };
      const auto a = point (.125), z = point (.875);
      guides.push_back ({ { a.x, a.y, z.x, z.y } });
    }
  const bool portrait = b.width < b.height;
  const auto axis = portrait ? ashift_axis::horizontal : ashift_axis::vertical;
  const auto fit = ashift_fit (p, axes, guides, axis, false, true, portrait);
  check (fit && std::abs (fit->lensshift_v - std::log (2.)) < .001
         && fit->lensshift_h == 0 && fit->rotation == 0);
}

void
_sensor (int exif, backend target)
{
  constexpr pixel_rect bounds{ 0, 0, 120, 80 };
  const pinned_source src (std::array<std::uint8_t, 1>{ 73 });
  input_facts facts{ .decoder = image_decoder::bayer,
                     .full = bounds,
                     .active = bounds,
                     .exif_orientation = exif,
                     .cfa = { { 1, 2, 0, 1 } },
                     .white = 16384 };
  auto raw = sample_buffer<std::uint16_t>::allocate (
      bounds, { color_model::none, channel_role::sensor });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      raw (x, y) = 1 + x + bounds.width * y;
  const decoded_image original{ src.id (), facts, raw };
  revision_resources resources;
  resources.originals.emplace (src.id (), src);
  constexpr instance_id light{ 3 }, perspective{ 5 };
  constexpr mask_id spot{ 1 };
  edit image{};
  image.source = src.id ();
  image.input = facts.traits ();
  image.stack
      = { { { 1 }, rawprepare_settings{ cases::unbalanced } },
          { { 2 }, demosaic_settings{ reconstruction::monochrome } },
          { light, exposure_settings{ 1 }, true, spot },
          { { 4 }, scalepixels_settings{ 2 } },
          { perspective, ashift_settings{ .lensshift_v = std::log (2.f) } },
          { { 6 }, flip_settings{ orientation::upright } } };
  // desqueeze maps (42,40) to (84,40). before the final orientation
  // 2:1 keystone gives (160 + (84-120) * 8/9, 80 * 2/3)
  const auto center = _display (exif, bounds, { 42, 40 });
  const auto size = _bounds (exif, bounds);
  const mask_point mark{ float ((center.x + .5) / size.width),
                         float ((center.y + .5) / size.height) };
  image.masks.emplace (spot, mask{ light, ellipse{ mark, .06f, .06f } });
  const auto saved = cases::valid (image);
  check (*decode_edit (encode_edit (saved)) == image);
  for (double scale : { 1., .5 })
    {
      render_options options{ .region = {},
                              .grid = { scale },
                              .purpose = render_purpose::export_file,
                              .plane = spot,
                              .resize_early = scale != 1 };
      options.region = photo_bounds (image, original, options);
      const edit_projection map (image, light, original_frame (original),
                                 options);
      const auto q = map.forward (mark);
      // the reflected half grid starts at the other end of 319 columns
      const double extra = scale == .5 && (exif == 2 || exif >= 7) ? .5 : 0;
      _near (
          q,
          { (128. + .5) * scale - .5 + extra, (160. / 3 + .5) * scale - .5 },
          1e-4);
      check (map.normalize (q) == mark);
      const auto whole = evaluate_photo (
          capture_request (saved, resources, options), original);
      const int x = int (std::round (q.x)), y = int (std::round (q.y));
      check ((*whole.plane) (x, y) > .99f && (*whole.plane) (x + 18, y) == 0);
      check (std::abs (whole.pixels (x, y) - 2 * raw (42, 40) / 16384.) < .02);
      options.region = { x - 13, y - 7, 34, 18 };
      tile_stats stats;
      const auto tile = evaluate_tiled (
          capture_request (saved, resources, options), original,
          memory_budget (64 << 20), { 13, 11, false, &stats, target });
      check (!stats.retry_code && stats.tiles > 1
             && (target == backend::cpu || stats.device_tiles == stats.tiles));
      check (cases::same (tile.pixels, whole.pixels.crop (options.region),
                          .0005f));
      check (cases::same (*tile.plane, whole.plane->crop (options.region),
                          .0005f));
    }
}
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  for (int exif = 1; exif <= 8; ++exif)
    {
      _landmarks (exif);
      _fit (exif);
    }
  for (int exif : { 2, 6, 7, 8 })
    _sensor (exif, device);
}
