/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/denoiseprofile/settings.h"
#include "ops/hazeremoval/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/render.h"

using namespace dt;
using namespace dt::ops;
using cases::check, cases::close;

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "opencl"
                          ? backend::opencl
                          : backend::vulkan;
  constexpr pixel_rect frame{ 0, 0, 192, 128 }, region{ 15, 19, 9, 7 };
  auto pixels = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      for (int c = 0; c < 4; ++c)
        pixels (x, y, c) = c == 3 ? .375f : x >= 144 ? .75f : .125f;

  const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto original = cases::rgb_original (source.id (), pixels);
  const auto compare = [&] (const operation_values &values, bool measured)
    {
      edit image{};
      image.source = source.id ();
      image.stack = { { { 1 }, values } };
      render_options options{ .region = { 0, 0, 96, 64 },
                              .grid = { .5 },
                              .purpose = render_purpose::export_file,
                              .filters = { .scaling = pixel_filter::bilinear },
                              .resize_early = true };
      const auto capture = [&]
        { return capture_request (cases::valid (image), resources, options); };
      const auto whole = capture ();
      const auto plan = cases::plan (whole, original);
      const auto &step = plan.stages.back ().steps.back ();
      check (step.frame.scale == .5
             && pixel_rect (step.frame.bounds) == options.region);
      check (step.op.spec->analysis (step.op.settings, step.frame).has_value ()
             == measured);
      const auto reference = evaluate_photo (whole, original);
      options.region = region;
      tile_stats stats;
      const auto part
          = evaluate_tiled (capture (), original, memory_budget (64 << 20),
                            { 5, 4, false, &stats, device });
      check (!stats.whole_frame && stats.tiles == 4 && !stats.retry_code
             && stats.max_input_pixels < frame.width * frame.height
             && stats.device_tiles == (device == backend::cpu ? 0u : 4u));
      check (part.pixels.bounds () == region);
      for (int y = region.y; y < region.y + region.height; ++y)
        for (int x = region.x; x < region.x + region.width; ++x)
          {
            for (int c = 0; c < 3; ++c)
              close (part.pixels (x, y, c), reference.pixels (x, y, c),
                     device == backend::cpu ? 1.e-6 : 4.e-4);
            check (part.pixels (x, y, 3) == .375f);
          }
      return part.pixels (region.x, region.y);
    };

  // the bright strip is outside every application window but fills more
  // than the brightest five percent of the eroded image
  const double transmission = 1 - .5 * .125 / .75;
  close (compare (hazeremoval_settings{ .5f, 1 }, true),
         .75 + (.125 - .75) / transmission, 1.e-6);
  close (compare (hazeremoval_settings{ 0, 1 }, false), .125, 0);
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      pixels (x, y, 0) += ((x / 2 + y / 2) % 3) * .002f;
  for (const auto mode : { denoise_mode::wavelets, denoise_mode::wavelets_auto,
                           denoise_mode::nlmeans })
    compare (denoiseprofile_settings{ .mode = mode, .nbhood = 1 },
             mode != denoise_mode::nlmeans);
}
