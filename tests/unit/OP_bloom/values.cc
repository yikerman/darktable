/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/crop/settings.h"
#include "runtime/operation.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <utility>

using namespace dt;

static void
_expect (float actual, double expected,
         std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected) < 2e-5))
    {
      std::fprintf (stderr, "line %u: got %.9g, expected %.9g\n", at.line (),
                    actual, expected);
      std::abort ();
    }
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  constexpr sample_format lab{ color_model::lab, channel_role::alpha };
  auto params = defaults ("bloom");
  const memory_budget budget (2 * 1024 * 1024);
  const auto apply = [&] (const image_buffer &in)
    {
      auto result = cases::apply (params, in, device, budget);
      if (result.stats.target != device || result.pixels.grid () != in.grid ())
        throw std::runtime_error ("unexpected bloom backend or grid");
      return result.pixels;
    };

  if (cases::reach (params, 9999, 7) != 8 * 53
      || cases::reach (params, 9999, 7, .5) != 8 * 27)
    return 1;
  auto swatch = image_buffer::allocate ({ 0, 0, 1, 1 }, lab);
  for (int c = 0; c < 4; ++c)
    swatch (0, 0, c) = 0;
  swatch (0, 0) = 75;
  _expect (apply (swatch) (0, 0), 75);
  swatch (0, 0) = 76;
  _expect (apply (swatch) (0, 0), 97.84201157);

  params.fields.at ("size") = 100.f;
  params.fields.at ("strength") = 99.f;
  params.fields.at ("threshold") = 80.f;
  if (cases::reach (params, 9999, 7, 2) != 8 * 256)
    return 2;
  swatch (0, 0) = 125;
  _expect (apply (swatch) (0, 0), 62.5);

  // with gain two only the last sample exceeds the cutoff. all three
  // see the same 81/3 mean, even at the boundary of this one-row image.
  auto peaks = image_buffer::allocate ({ 11, 3, 3, 1 }, lab);
  for (int x = 11; x <= 13; ++x)
    {
      peaks (x, 3) = 40 + (x - 12) * .5f;
      peaks (x, 3, 1) = -x;
      peaks (x, 3, 2) = 2 * x;
      peaks (x, 3, 3) = (x - 11) * .5f;
    }
  const auto out = apply (peaks);
  for (int x = 11; x <= 13; ++x)
    {
      _expect (out (x, 3), 27 + .73 * peaks (x, 3));
      for (int c = 1; c < 4; ++c)
        if (out (x, 3, c) != peaks (x, 3, c))
          return 3;
    }

  const pixel_rect row{ -20, 4, 41, 1 };
  params.fields.at ("size") = 0.f;
  for (double scale : { 1., .5 })
    {
      auto impulse = image_buffer::allocate (row, lab, { scale });
      for (int x = -20; x <= 20; ++x)
        for (int c = 0; c < 4; ++c)
          impulse (x, 4, c) = 0;
      impulse (0, 4) = 50;
      const auto filtered = apply (impulse);
      const int reach = scale == 1 ? 16 : 8;
      if (cases::needs (params, row, { 0, 4, 1, 1 }, scale)
          != pixel_rect{ -reach, 4, 2 * reach + 1, 1 })
        return 4;
      // center and endpoint coefficients of (1 + x + ... + x^(2r))^8
      const int paths = scale == 1 ? 390625 : 6561;
      _expect (filtered (0, 4),
               50 + 50. * (scale == 1 ? 38165 : 1107) / paths);
      _expect (filtered (reach, 4), 100. / paths);
      _expect (filtered (-reach - 1, 4), 0);
    }
  const auto scratch = cases::scratch (params, 3, peaks.bounds ());
  if (!scratch)
    return 5;
  try
    {
      cases::apply (params, peaks, backend::cpu,
                    memory_budget (scratch + 3 * 4 * sizeof (float) - 1));
      return 6;
    }
  catch (const std::bad_alloc &)
    {
    }

  const pixel_rect bounds{ 0, 0, 79, 59 };
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      {
        for (int c = 0; c < 3; ++c)
          rgb (x, y, c) = (x == 20 || y == 21) ? .4f : .04f;
        rgb (x, y, 3) = .375f;
      }
  pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  edit image{};
  image.source = source.id ();
  image.stack = { { instance_id{ 1 }, params, true, mask_id{ 2 } } };
  image.masks.emplace (mask_id{ 2 }, mask{ instance_id{ 1 }, .5f });
  if (*decode_edit (encode_edit (cases::valid (image))) != image)
    return 7;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  const auto request
      = capture_request (cases::valid (image), available, { bounds });
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, rgb };
  const auto reference = evaluate_photo (request, original);
  tile_stats stats;
  const auto tiled = evaluate_tiled (request, original, budget,
                                     { 20, 21, false, &stats, device });
  if (stats.tiles != 12 || stats.max_input_pixels > 52 * 53
      || stats.whole_frame
      || (device != backend::cpu && stats.device_tiles != stats.tiles))
    return 8;
  if (!(tiled.pixels (19, 20) > rgb (19, 20)))
    return 9;
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      for (int c = 0; c < 4; ++c)
        _expect (tiled.pixels (x, y, c), reference.pixels (x, y, c));
  // crop keeps both bloom instances on the half-size grid. the final resize
  // adds its own support before the two eight-sample bloom halos
  auto small = image_buffer::allocate (bounds, rgb.format (), { .5 });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      for (int c = 0; c < 4; ++c)
        small (x, y, c) = rgb (x, y, c);
  image.stack.push_back (
      { instance_id{ 2 }, crop_settings{ .1f, .05f, .9f, .95f } });
  image.stack.push_back ({ instance_id{ 3 }, params });
  const decoded_image scaled{ source.id (), facts, small };
  constexpr pixel_rect region{ 23, 22, 3, 2 };
  constexpr std::array filters{
    std::pair{ pixel_filter::bilinear, 1 },
    std::pair{ pixel_filter::bicubic, 2 },
    std::pair{ pixel_filter::lanczos2, 2 },
    std::pair{ pixel_filter::lanczos3, 3 },
  };
  for (const auto &[filter, radius] : filters)
    {
      const auto cropped = capture_request (
          cases::valid (image), available,
          { .region = region, .filters = { .scaling = filter } });
      const auto center
          = evaluate_tiled (cropped, scaled, budget,
                            { region.width, region.height, false, &stats });
      const auto halo = 8 + 8 + std::size_t (radius);
      const auto area = (region.width + 2 * halo) * (region.height + 2 * halo);
      if (stats.max_input_pixels != area)
        return 11;
      const auto whole = evaluate_photo (cropped, scaled);
      for (int y = region.y; y < region.y + region.height; ++y)
        for (int x = region.x; x < region.x + region.width; ++x)
          for (int c = 0; c < 4; ++c)
            _expect (center.pixels (x, y, c), whole.pixels (x, y, c));
    }
  params.fields.at ("threshold") = 101.f;
  // such settings never reach the operation
  if (valid_operation (params))
    return 10;
}
