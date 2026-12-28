/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/demosaic/capture.h"
#include "ops/demosaic/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/dispatch.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"

using namespace dt;
using namespace dt::ops;
using cases::check;
using cases::close;

// 568e41788a src/iop/demosaicing/capture.c:144-207,422-460. count only
// green diagonals away from clipping in the central part of the active area
static double
_radius (const decoded_image &source, pixel_rect active, int black)
{
  const auto sample = [&] (int x, int y)
    { return (source.raw () (x, y) - black) / (16383. - black); };
  const int left = active.x + active.width / 30 * 6;
  const int top = active.y + active.height / 30 * 6;
  const int right = active.x + 4 * active.width / 5;
  const int bottom = active.y + 4 * active.height / 5;
  double maximum = 1;
  for (int y = top + 4; y < bottom - 4; ++y)
    for (int x = left + 5; x < right - 4; ++x)
      {
        if (source.facts.cfa.at (x, y) != 1)
          continue;
        for (int d : { -1, 1 })
          {
            const double a = sample (x, y), b = sample (x + d, y + 1);
            if (std::min (a, b) <= .005 || std::max (a, b) <= .01)
              continue;
            const double neighbor
                = a >= b ? std::max ({ sample (x - 1, y - 1),
                                       sample (x + 1, y - 1),
                                       sample (x + 1, y + 1) })
                         : std::max ({ a, sample (x, y + 2),
                                       sample (x + 2 * d, y),
                                       sample (x + 2 * d, y + 2) });
            if (neighbor < .9)
              maximum = std::max (maximum, std::max (a, b) / std::min (a, b));
          }
      }
  return std::min (1.5, 1 / std::sqrt (std::log (maximum)));
}

int
main ()
{
  const auto file = pinned_source::read (DT_CAMERA).value ();
  auto raw = decode_source (file);
  check (raw.integer_mosaic () && raw.facts.kind () == input_kind::bayer);
  raw.facts.exif_orientation = 6;
  revision_resources resources;
  resources.originals.emplace (file.id (), file);
  auto image = *initial_edit (raw);
  const auto full = raw.facts.full;
  const pixel_rect active{ (full.width / 2 - 600) | 1,
                           (full.height / 2 - 500) | 1, 1201, 1003 };
  const instance_id id{ 2 };
  const demosaic_settings settings{ .method = reconstruction::rcd,
                                    .sharpen = true };
  rawprepare_settings prepare{ .reference_gains = cases::unbalanced,
                               .borders = std::array{
                                   active.x, active.y,
                                   full.width - active.x - active.width,
                                   full.height - active.y - active.height } };
  image.stack = { { { 1 }, prepare }, { id, settings } };
  render_dispatch engine ({ .edge = 383, .work_bytes = 64 << 20 });
  const auto measure = [&] (pixel_rect region, sample_grid grid = {})
    {
      const auto request
          = capture_request (cases::valid (image), resources,
                             { .region = region,
                               .grid = grid,
                               .purpose = render_purpose::export_file,
                               .through = id });
      return engine.analyze (request, raw, capture_analysis)
          .as<demosaic_settings::measurement> ();
    };
  check (cases::refuses ([&] { measure (photo_bounds (image, raw)); }));
  check (cases::refuses ([&] { measure (active, { .5 }); }));
  float prior = 0;
  for (const int black : { 0, 256 })
    {
      prepare.levels.emplace ();
      prepare.levels->black.fill (black);
      prepare.levels->white = 16383;
      image.stack.front ().params = prepare;
      const auto found = measure (active);
      const auto expected = _radius (raw, active, black);
      std::fprintf (
          stderr,
          "black %d, radius %.8f (calculated %.8f), sensitivity %.6f\n", black,
          found.radius, expected, found.sensitivity);
      close (found.radius, expected, 1e-6);
      close (found.sensitivity, .24, 1e-6);
      check (found.radius != prior && found.radius != .5f
             && found.radius < 1.5f);
      check (image.stack.back ().params.as<demosaic_settings> () == settings);
      prior = found.radius;
    }
  // the reduction truncates the camera default to hundredths
  raw.facts.iso = 600;
  raw.facts.white = 16383;
  close (measure (active).sensitivity, .29, 1e-6);
}
