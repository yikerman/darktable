/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "codecs/render_assets.h"
#include "ops/ashift/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "session/jobs/export_batch.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/support/profile.h"

#include <print>

using namespace dt;
using namespace dt::ops;
using cases::check;

static void
_growth (const cases::profile &paths)
{
  const auto path = paths.output / "quarter-turn.tif";
  const std::string header = "P6\n1600 900\n255\n";
  std::vector<std::uint8_t> bytes (header.begin (), header.end ());
  bytes.resize (header.size () + 1600 * 900 * 3, 255);
  const pinned_source source (bytes);
  edit image{};
  image.source = source.id ();
  const ashift_settings turn{ .rotation = 90,
                              .lensshift_v = 1.1f,
                              .cropmode = ashift_crop::off };
  image.stack = { { { 1 }, turn } };
  photo_export item{ { 1 }, cases::valid (image), {}, { path } };
  item.resources.originals.emplace (source.id (), source);

  // the rotated y range is [-350,1249]. at 6x3 the lower endpoint
  // instead crosses the pole of 1 + y * (exp(shift) - 1) / height
  const double k = std::exp (double (turn.lensshift_v));
  const auto weight = [k] (double y) { return 1 + y * (k - 1) / 900; };
  const int width = int (1 + 899 * (2 * k / (k + 1)) / weight (-350));
  const int height
      = int (1 + k * (1249 / weight (1249) + 350 / weight (-350)));
  check (width * height > 4 * 1600 * 900);
  constexpr double scale = .0033;
  check (grid_map ({ 0, 0, 1600, 900 }, 1, { scale }).bounds ()
         == pixel_rect{ 0, 0, 6, 3 });
  const auto results = run_batch (photo_batch{ { item }, { .scale = scale } });
  check (results.front ().file->status == file_status::delivered);
  const auto result = decode_source (pinned_source::read (path).value ());
  const auto &rgb = result.rgb ();
  const auto b = rgb.bounds ();
  std::println (stderr, "native {}x{}, scale {}, TIFF {}x{}", width, height,
                scale, b.width, b.height);
  check (b == pixel_rect{ 0, 0, int (width * scale), int (height * scale) });
  check (rgb (10, 16) > .99f && rgb (2, 15) < .001f);
}

static void
_reordered ()
{
  cases::labels photo (40, 30);
  const mask_id id{ 1 };
  auto image = photo.photo (
      { { { 1 }, crop_settings{ .left = 3.f / 40, .right = 37.f / 40 } },
        { { 2 }, flip_settings{ orientation::horizontal } },
        { { 3 },
          ashift_settings{ .rotation = 90,
                           .lensshift_v = std::log (2.f),
                           .cl = .125f,
                           .cr = .875f } },
        { { 4 }, exposure_settings{}, true, id } });
  auto ramp = image_buffer::allocate (
      { 0, 0, 31, 35 }, { color_model::none, channel_role::coverage });
  for (int y = 0; y < 35; ++y)
    for (int x = 0; x < 31; ++x)
      ramp (x, y) = (x + y) / 64.f;
  const auto asset = encode_raster (ramp);
  photo.resources.assets.emplace (asset.id (), asset);
  image.masks.emplace (id, mask{ { 3 }, asset.id () });
  const photo_delivery delivery{ .scale = .25,
                                 .filters = { pixel_filter::bilinear,
                                              pixel_filter::bilinear },
                                 .all_masks = true };
  const auto options
      = delivery_options (delivery, image, photo.image, color_model::rgb);
  check (options.resize_early && options.region == pixel_rect{ 0, 0, 7, 8 });
  const edit_projection view (image, { 1 }, original_frame (photo.image),
                              options);

  // after cropping and mirroring, the quarter turn gives (32-y,34-x).
  // the keystone starts at (-3,-30/7), then removes 31/6 on the left
  const double u = 3.5 * 4 - .5 - 3 + 31. / 6;
  const double v = 4.5 * 4 - .5 - 30. / 7;
  const double z = v / (2 - v / 30);
  const double x = 34 - z, y = 15 - .75 * (u - 17) * (1 + z / 30);
  const auto p = view.reverse ({ 3, 4 });
  std::println (stderr, "reordered projection ({}, {}), expected ({}, {})",
                p.x, p.y, (x + .5) / 4 - .5, (y + .5) / 4 - .5);
  check (std::hypot (4 * (p.x + .5) - .5 - x, 4 * (p.y + .5) - .5 - y) < 1e-5);
  const auto q = view.forward (p);
  check (std::hypot (q.x - 3, q.y - 4) < 1e-8);
  const auto request = photo.request (image, options);
  const auto result = evaluate_photo (request, photo.image);
  check (std::abs (result.pixels (3, 4) - (1 + x + 100 * y)) < .002);
  const auto tiles = evaluate_tiled (request, photo.image,
                                     memory_budget (1 << 20), { 1, 1 });
  check (cases::same (tiles.pixels, result.pixels, .002f));
  const auto &coverage = result.masks.at (instance_id{ 4 });
  check (std::abs (coverage (3, 4) - (13.5 + 17.5) / 64) < 1e-6);
  check (cases::same (tiles.masks.at (instance_id{ 4 }), coverage, 1e-6f));
}

int
main ()
{
  cases::profile paths;
  _growth (paths);
  _reordered ();
}
