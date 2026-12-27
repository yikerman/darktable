/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/prepare.h"
#include "ops/crop/settings.h"
#include "runtime/spatial.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/host.h"

#include <cmath>

using namespace dt;

int
main ()
{
  const pixel_rect full{ 7, 13, 5, 3 };
  auto image = image_buffer::allocate (
      full, { color_model::rgb, channel_role::alpha });
  auto plane = image_buffer::allocate (
      full, { color_model::none, channel_role::coverage });
  for (int y = 13; y < 16; ++y)
    for (int x = 7; x < 12; ++x)
      {
        plane (x, y) = x == 9 && y == 14 ? 1.f : 0.f;
        image (x, y, 0) = plane (x, y);
        image (x, y, 1) = -.25f;
        image (x, y, 2) = 2.f;
        image (x, y, 3) = .75f;
      }
  const pixel_rect area{ 8, 13, 4, 3 };
  const grid_map mirror (area, 2);
  constexpr auto tent = pixel_filter::bilinear;
  if (cases::transport (image, mirror, tent, pixel_rect{ -8, 0, 4, 4 }))
    return 2;
  const auto proof = cases::transport (image, mirror, tent).value ();
  if (proof (2, 1, 0) != 1
      || cases::transport (plane, mirror, tent).value () (2, 1) != 1)
    return 3;

  for (double scale : { .5, 1., 1.75, 2. })
    {
      const grid_map zoom (area, 2, { scale });
      const auto scaled = cases::transport (image, zoom, tent).value ();
      const auto mask = cases::transport (plane, zoom, tent).value ();
      const auto strip
          = cases::transport (image, zoom, tent, pixel_rect{ -1, 0, 3, 2 })
                .value ();
      if (strip.bounds () != pixel_rect{ 0, 0, 2, 2 })
        return 4;
      for (int y = 0; y < scaled.bounds ().height; ++y)
        for (int x = 0; x < scaled.bounds ().width; ++x)
          {
            if (scaled (x, y, 0) != mask (x, y)
                || std::abs (scaled (x, y, 1) + .25f) > 1e-6f
                || std::abs (scaled (x, y, 2) - 2) > 1e-6f)
              return 5;
            if (x < 2 && y < 2 && strip (x, y, 0) != scaled (x, y, 0))
              return 6;
          }
      if (scale == 2 && scaled (4, 2, 0) != .5625f)
        return 7;
    }

  const pinned_source original (std::array<std::uint8_t, 1>{ 1 });
  revision_resources resources;
  resources.originals.emplace (original.id (), original);
  edit cropped{};
  cropped.source = original.id ();
  cropped.stack = { { instance_id{ 3 }, crop_settings{ .2f } } };
  const auto value = cases::valid (cropped);
  render_options tool{ full };
  tool.unframed = { instance_id{ 3 } };
  const auto frame_of
      = [&] (const edit &) { return operation_frame{ { 0, 0, 9, 14 } }; };
  const auto preview
      = prepare_render (capture_request (value, resources, tool), frame_of);
  const auto committed = prepare_render (
      capture_request (value, resources, { mirror.bounds () }), frame_of);
  if (!preview.stages.back ().steps.empty ()
      || !committed.stages.back ().steps.at (0).apply)
    return 8;
  if (image (9, 14, 0) != 1 || image.bounds () != full)
    return 9;
}
