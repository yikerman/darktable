/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/OP_crop/labels.h"

using namespace dt;
using cases::check, cases::label;

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  for (const double scale : { 1., .5 })
    {
      const cases::labels photo (29, 23, scale);
      cases::check_geometry (defaults ("bend"), photo);
      cases::check_geometry (crop_settings{ .3f, .1f, .7f, .8f }, photo);

      // two curved changes with a crop between them, a shape that belongs to
      // the first picture and is used in the last one
      const instance_id first{ 1 }, bend{ 2 }, trim{ 3 }, again{ 4 },
          last{ 5 };
      const mask_id shape{ 6 };
      auto image
          = photo.photo ({ { first, exposure_settings{ 0 } },
                           { bend, defaults ("bend") },
                           { trim, crop_settings{ .2f, .1f, .9f, .85f } },
                           { again, defaults ("bend") },
                           { last, exposure_settings{ 1 }, true, shape } });
      image.masks = {
        { shape,
          { first, ellipse{ .center = { .5f, .5f }, .rx = .2f, .ry = .2f } } }
      };
      render_options options{};
      options.plane = shape;
      const auto whole = photo.render (image, options);
      for (const auto &[width, height] : { std::pair{ 1, 1 }, { 7, 5 } })
        {
          tile_stats stats;
          const auto tiled
              = evaluate_tiled (photo.request (image, options), photo.image,
                                memory_budget (64 << 20),
                                { width, height, false, &stats, device });
          // a device rounds the last bits of values up to 20000 differently
          check (cases::same (whole.pixels, tiled.pixels,
                              device == backend::cpu ? 1e-3f : .02f)
                 && cases::same (*whole.plane, *tiled.plane)
                 && !stats.whole_frame && !stats.retry_code);
        }

      // the center of the shape lies where the projection says, on the
      // photograph and in its mask
      const edit_projection points (image, first, photo_frame (photo.image));
      const auto center = points.forward (mask_point{ .5f, .5f });
      const auto r = whole.pixels.bounds ();
      const int u = int (std::floor (center.x)),
                v = int (std::floor (center.y));
      check (contains (r, { u, v, 2, 2 }));
      double value = 0, coverage = 0;
      for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i)
          {
            const double weight = (i ? center.x - u : u + 1 - center.x)
                                  * (j ? center.y - v : v + 1 - center.y);
            value += weight * whole.pixels (u + i, v + j);
            coverage += weight * (*whole.plane) (u + i, v + j);
          }
      // twice, because the mask selects the second exposure
      check (std::abs (value - 2 * label (14, 11)) < 25
             && std::abs (coverage - 1) < 1e-6);
      const auto back = points.normalize (center);
      check (std::abs (back.x - .5f) < 1e-6 && std::abs (back.y - .5f) < 1e-6);
    }
}
