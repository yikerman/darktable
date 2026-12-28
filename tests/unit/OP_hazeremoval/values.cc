/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "ops/hazeremoval/process.h"
#include "ops/hazeremoval/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <source_location>

using namespace dt;
using dt::ops::hazeremoval_settings;

static void
_expect (double actual, double expected, double tolerance = 2e-5,
         std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= tolerance))
    {
      std::fprintf (stderr, "line %u: got %.9g, expected %.9g\n", at.line (),
                    actual, expected);
      std::abort ();
    }
}

static constexpr std::array<float, 4> ground{ .16f, .32f, .24f, .375f };
static constexpr std::array<float, 4> sky{ .55f, .66f, .80f, .625f };

static image_buffer
_landscape (sample_grid grid, int horizon = 94)
{
  auto image = image_buffer::allocate (
      { -9, 7, 140, 60 }, { color_model::rgb, channel_role::alpha }, grid);
  for (int y = 7; y < 67; ++y)
    for (int x = -9; x < 131; ++x)
      {
        auto pixel = x >= horizon ? sky : ground;
        if (x == 48 && y == 26)
          pixel = { -0.03f, 1.3f, 2.f, .9f };
        for (int c = 0; c < 4; ++c)
          image (x, y, c) = pixel[c];
      }
  return image;
}

// independently select the quantiles by sorting the sample populations
static std::array<double, 4>
_atmosphere (const image_buffer &image, int radius)
{
  const auto [x0, y0, w, h] = image.bounds ();
  std::vector<float> dark, brightness;
  for (int y = y0; y < y0 + h; ++y)
    for (int x = x0; x < x0 + w; ++x)
      {
        float value = image (x, y, 0);
        for (int j = std::max (y0, y - radius);
             j <= std::min (y0 + h - 1, y + radius); ++j)
          for (int i = std::max (x0, x - radius);
               i <= std::min (x0 + w - 1, x + radius); ++i)
            value = std::min (
                { value, image (i, j, 0), image (i, j, 1), image (i, j, 2) });
        dark.push_back (value);
      }
  const auto quantile = [] (std::vector<float> sorted)
    {
      std::ranges::sort (sorted);
      return sorted[sorted.size () * 19 / 20];
    };
  const auto at
      = [&] (int x, int y) { return std::size_t (y - y0) * w + x - x0; };
  const auto light = [&] (int x, int y)
    { return image (x, y, 0) + image (x, y, 1) + image (x, y, 2); };
  const float haze = quantile (dark);
  for (int y = y0; y < y0 + h; ++y)
    for (int x = x0; x < x0 + w; ++x)
      if (dark[at (x, y)] >= haze)
        brightness.push_back (light (x, y));
  const float threshold = quantile (std::move (brightness));
  double count = 0;
  std::array<double, 4> result{};
  for (int y = y0; y < y0 + h; ++y)
    for (int x = x0; x < x0 + w; ++x)
      if (dark[at (x, y)] >= haze && light (x, y) >= threshold)
        {
          ++count;
          for (int c = 0; c < 3; ++c)
            result[c] += image (x, y, c);
        }
  for (int c = 0; c < 3; ++c)
    result[c] /= count;
  result[3] = haze > 0 ? -1.125 * std::log (haze)
                       : .5 * std::log (std::numeric_limits<float>::max ());
  return result;
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (32 * 1024 * 1024);
  const auto defaults = dt::defaults ("hazeremoval");
  if (defaults.get ("strength") != .2f || defaults.get ("distance") != .2f)
    return 1;
  const auto estimate = [&] (const image_buffer &image)
    {
      auto result
          = run_device (device, budget, {}, [&] (device_chain &chain)
                          { return ops::estimate_haze (chain, image); });
      if (result.stats.target != device || result.stats.submitted != 2)
        std::abort ();
      return result.pixels;
    };
  const auto apply
      = [&] (const image_buffer &image, float strength, float distance)
    {
      auto result = cases::apply (hazeremoval_settings{ strength, distance },
                                  image, device, budget);
      if (result.stats.target != device
          || image.grid () != result.pixels.grid ())
        std::abort ();
      return result.pixels;
    };

  for (const auto grid : { sample_grid{}, sample_grid{ .5 } })
    {
      const auto scene = _landscape (grid);
      const pixel_rect land{ -9, 7, 100, 60 };
      const auto local = scene.crop (land);
      for (const auto &image : { scene, local })
        {
          const auto atmosphere = estimate (image);
          const auto independent
              = _atmosphere (image, grid.scale == 1 ? 6 : 4);
          for (int c = 0; c < 4; ++c)
            _expect (atmosphere (0, 0, c), independent[c]);
          _expect (independent[0],
                   image.bounds () == land ? ground[0] : sky[0]);
        }

      for (float strength : { -.5f, 0.f, .5f, 1.f })
        for (float distance : { 0.f, .2f, 1.f })
          {
            const auto output = apply (scene, strength, distance);
            const double t = std::max (1. - strength * ground[0] / sky[0],
                                       std::pow (sky[0], 1.125 * distance));
            for (int c = 0; c < 3; ++c)
              _expect (output (15, 36, c), sky[c] + (ground[c] - sky[c]) / t);
            _expect (output (15, 36, 3), ground[3], 0);
            _expect (output (48, 26, 3), .9f, 0);
            if (strength == 0)
              for (int c = 0; c < 4; ++c)
                _expect (output (48, 26, c), scene (48, 26, c), 0);
            if (!(output (48, 26, 2) > 1))
              return 2;
          }
    }

  // five percent of the sample is 420 pixels. An 11-column sky strip
  // survives 4-pixel erosion in seven columns, versus five at full size.
  _expect (estimate (_landscape ({}, 120)) (0, 0, 3),
           -1.125 * std::log (ground[0]));
  _expect (estimate (_landscape ({ .5 }, 120)) (0, 0, 3),
           -1.125 * std::log (sky[0]));

  const auto full = _landscape ({});
  const auto bounds = full.bounds ();
  auto changed = apply (full.crop ({ -9, 7, 100, 60 }), .5f, 1.f);
  _expect (changed (15, 36, 0), ground[0]);
  const auto original = apply (full, .5f, 1.f);
  if (!(original (15, 36, 0) < changed (15, 36, 0)
        && cases::needs (defaults, bounds, { 15, 36, 5, 3 }) == bounds))
    return 3;

  const pixel_rect sample{ 35, 34, 4, 4 };
  const auto reach = ops::haze_application_reach (1.);
  const auto support = grown (sample, reach, bounds);
  if (reach != 30 || ops::haze_application_reach (.5) != 20
      || support.x + support.width >= 94)
    return 4;
  const auto atmosphere = estimate (full);
  const auto window
      = run_device (device, budget, {},
                    [&] (device_chain &chain)
                      {
                        return ops::apply_haze (chain, full.crop (support),
                                                atmosphere, { .5f, 1 });
                      });
  if (window.stats.target != device)
    return 5;
  for (int y = sample.y; y < sample.y + sample.height; ++y)
    for (int x = sample.x; x < sample.x + sample.width; ++x)
      for (int c = 0; c < 4; ++c)
        _expect (window.pixels (x, y, c), original (x, y, c));

  pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.stack = { { instance_id{ 1 }, hazeremoval_settings{ .5f, 1 }, true,
                    mask_id{ 2 } } };
  image.masks.emplace (mask_id{ 2 }, mask{ instance_id{ 1 }, .25f });
  const auto saved = cases::valid (image);
  if (*decode_edit (encode_edit (saved)) != image)
    return 6;
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = image.working;
  const decoded_image decoded{ source.id (), facts, full };
  for (const auto grid : { sample_grid{}, sample_grid{ .5 } })
    {
      render_options options{ .region = {}, .grid = grid };
      const auto frame = photo_bounds (image, decoded, options);
      options.region = frame;
      auto request = capture_request (saved, resources, options);
      tile_stats stats;
      const auto whole = evaluate_tiled (request, decoded, budget,
                                         { 13, 11, false, &stats, device });
      if (stats.whole_frame || stats.tiles <= 1 || stats.retry_code
          || stats.max_input_pixels
                 >= std::size_t (bounds.width) * bounds.height)
        return 7;
      if (grid.scale == 1)
        _expect (whole.pixels (15, 36),
                 .75 * ground[0] + .25 * original (15, 36));
      const auto oracle = evaluate_photo (request, decoded);
      options.region = { frame.x + 18, frame.y + 12, 8, 7 };
      request = capture_request (saved, resources, options);
      const auto region = evaluate_tiled (request, decoded, budget,
                                          { 4, 4, false, &stats, device });
      if (stats.whole_frame || stats.tiles != 4 || stats.retry_code
          || stats.max_input_pixels
                 >= std::size_t (bounds.width) * bounds.height)
        return 8;
      const auto [x0, y0, w, h] = options.region;
      for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x)
          for (int c = 0; c < 4; ++c)
            {
              _expect (region.pixels (x, y, c), whole.pixels (x, y, c));
              _expect (region.pixels (x, y, c), oracle.pixels (x, y, c));
            }
    }
  // A crop after haze changes the framing. The same crop before haze
  // changes the photograph from which it estimates the atmosphere.
  crop_settings cut;
  cut.set_area (bounds, { -9, 7, 100, 60 });
  const instance crop{ instance_id{ 3 }, cut };
  for (bool before : { false, true })
    {
      auto cropped = image;
      cropped.stack.insert (
          before ? cropped.stack.begin () : cropped.stack.end (), crop);
      const auto request = capture_request (cases::valid (std::move (cropped)),
                                            resources, { { 24, 29, 1, 1 } });
      const auto pixel
          = evaluate_tiled (request, decoded, budget, { .device = device })
                .pixels;
      _expect (pixel (24, 29),
               before ? ground[0] : .75 * ground[0] + .25 * original (15, 36));
    }
}
