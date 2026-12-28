/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/defringe/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <source_location>

using namespace dt;
using ops::defringe_mode;
using ops::defringe_settings;

static void
_expect (float actual, double expected, double tolerance = .00002,
         std::source_location caller = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= tolerance))
    {
      std::fprintf (stderr, "line %u: got %.9g, expected %.9g\n",
                    caller.line (), actual, expected);
      std::abort ();
    }
}

// a stripe constant in y has a zero Gaussian derivative along y, so the
// separable derivative is zero. its chroma residual is exactly the stripe
// energy. count the samples on and off the stripe separately
constexpr double energy = 34 * 34 + 24 * 24;
static double
_fraction (int hits, double background)
{
  const double fringe = hits * background;
  return fringe / (fringe + (55 - hits) * (energy + background));
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const sample_format lab{ color_model::lab, channel_role::alpha };
  constexpr pixel_rect bounds{ -9, 7, 128, 128 };
  const memory_budget budget (16 * 1024 * 1024);
  const auto options
      = { defringe_mode::global_average, defringe_mode::local_average,
          defringe_mode::static_threshold };
  const auto run = [&] (const defringe_settings &p, const image_buffer &input)
    {
      const auto out = cases::apply (p, input, device, budget);
      if (out.stats.target != device || out.pixels.bounds () != input.bounds ()
          || out.pixels.grid () != input.grid ())
        throw std::runtime_error ("unexpected defringe execution");
      return out.pixels;
    };
  for (double scale : { 1., .5 })
    {
      auto input = image_buffer::allocate (bounds, lab, { scale });
      for (int remote : { 0, 10 })
        {
          for (int y = 0; y < bounds.height; ++y)
            for (int x = 0; x < bounds.width; ++x)
              {
                const bool stripe
                    = (x >= 62 && x < 66) || (x >= 112 && x < 112 + remote);
                const auto u = x + bounds.x, v = y + bounds.y;
                input (u, v) = x < 64 ? 35 : 70;
                input (u, v, 1) = stripe ? 34 : 0;
                input (u, v, 2) = stripe ? -24 : 0;
                input (u, v, 3) = float ((x + y) % 16) / 16;
              }
          for (const auto mode : options)
            {
              const defringe_settings p{ mode, float (4 / scale), 20 };
              const auto output = run (p, input);
              if (cases::needs (p, bounds, { 20, 30, 5, 6 }, scale) != bounds)
                return 1;
              for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
                for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
                  {
                    _expect (output (x, y), input (x, y), 0);
                    _expect (output (x, y, 3), input (x, y, 3), 0);
                  }
              const auto y = bounds.y + 64;
              const auto left_background
                  = mode == defringe_mode::global_average
                        ? energy * (4 + remote) / 128
                    : mode == defringe_mode::static_threshold
                        ? 33
                        : energy * 6 / 89;
              const auto right_background
                  = mode == defringe_mode::local_average ? energy * 7 / 89
                                                         : left_background;
              _expect (output (bounds.x + 63, y, 1),
                       34 * _fraction (27, left_background));
              _expect (output (bounds.x + 65, y, 2),
                       -24 * _fraction (27, right_background));
              _expect (output (bounds.x + 60, y, 1), 0, 0);
              if (mode == defringe_mode::local_average && !remote)
                {
                  // growing into column 61 borrows column 65's estimate
                  // from the preceding row. the first row starts at 33
                  _expect (output (bounds.x + 61, y, 1),
                           34 * _fraction (24, right_background));
                  _expect (output (bounds.x + 61, bounds.y, 1),
                           34 * _fraction (24, 33));
                }
            }
        }
    }

  for (const int width : { 16, 17 })
    {
      auto small = image_buffer::allocate ({ 1, -7, width, 17 }, lab);
      for (int y = -7; y < 10; ++y)
        for (int x = 1; x <= width; ++x)
          for (int c = 0; c < 4; ++c)
            small (x, y, c) = 32;
      auto result = cases::apply (defringe_settings{}, small, device, budget);
      if (result.stats.submitted != (width == 16 ? 0u : 1u))
        return 7;
      _expect (result.pixels (1, -7, 1), 32);
      _expect (result.pixels (1, -7, 3), 32, 0);
    }

  for (const float invalid :
       { .49f, 20.1f, std::numeric_limits<float>::quiet_NaN () })
    if (valid_operation (
            defringe_settings{ defringe_mode::global_average, invalid, 20 }))
      return 2;
  if (valid_operation (defringe_settings{ defringe_mode (3), 4, 20 })
      || valid_operation (
          defringe_settings{ defringe_mode::local_average, 4, 128.01f }))
    return 3;

  // a slanted four-column fringe straddles the luminance step and several
  // requested tile boundaries at both sampling grids
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
    for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
      {
        const int edge = bounds.x + 40 + (y - bounds.y) / 3;
        const float light = x < edge ? .13f : .41f;
        for (int c = 0; c < 3; ++c)
          rgb (x, y, c) = std::abs (x - edge) < 2 || x == edge - 2
                              ? light * (c == 1 ? .55f : 1.5f)
                              : light;
        rgb (x, y, 3) = .625f;
      }
  const pinned_source source (std::array<std::uint8_t, 1>{ 3 });
  revision_resources available;
  available.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  edit image{};
  image.source = source.id ();
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, rgb };
  edit blank = image;
  for (const auto mode : options)
    for (const double scale : { 1., .5 })
      {
        constexpr instance_id id{ 1 };
        constexpr mask_id coverage{ 2 };
        image.stack
            = { { id, defringe_settings{ mode, 4, 20 }, true, coverage } };
        image.masks.insert_or_assign (coverage, mask{ id, .5f });
        const auto valid = cases::valid (image);
        if (*decode_edit (encode_edit (valid)) != image)
          return 4;
        const pixel_rect region = scale == 1 ? pixel_rect{ 10, 25, 78, 68 }
                                             : pixel_rect{ 5, 13, 39, 34 };
        const auto request
            = capture_request (valid, available, { region, { scale } });
        const auto reference = evaluate_photo (request, original);
        const auto unedited_request = capture_request (
            cases::valid (blank), available, { region, { scale } });
        const auto unedited = evaluate_photo (unedited_request, original);
        tile_stats stats;
        const tile_options tiles{ 19, 17, false, &stats, device };
        const auto tiled = evaluate_tiled (request, original, budget, tiles);
        if (!stats.whole_frame || tiled.pixels.bounds () != region
            || stats.retry_code)
          return 5;
        // resampling can round even constant alpha on a fractional grid
        const auto untouched
            = evaluate_tiled (unedited_request, original, budget, tiles);
        if (untouched.pixels.bounds () != region
            || untouched.pixels.grid () != tiled.pixels.grid ()
            || stats.retry_code)
          return 5;
        float changed = 0;
        for (int y = region.y; y < region.y + region.height; ++y)
          for (int x = region.x; x < region.x + region.width; ++x)
            {
              for (int c = 0; c < 4; ++c)
                _expect (tiled.pixels (x, y, c), reference.pixels (x, y, c),
                         device == backend::cpu ? .000001 : .00012);
              _expect (tiled.pixels (x, y, 3), untouched.pixels (x, y, 3), 0);
              changed
                  = std::max (changed, std::abs (reference.pixels (x, y, 1)
                                                 - unedited.pixels (x, y, 1)));
            }
        if (!(changed > .005f))
          return 6;
        image.masks.at (coverage) = mask{ id, 0.f };
        const auto muted
            = evaluate_photo (capture_request (cases::valid (image), available,
                                               { region, { scale } }),
                              original);
        for (int y = region.y; y < region.y + region.height; ++y)
          for (int x = region.x; x < region.x + region.width; ++x)
            for (int c = 0; c < 4; ++c)
              _expect (muted.pixels (x, y, c), unedited.pixels (x, y, c));
      }
}
