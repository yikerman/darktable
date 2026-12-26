/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/soften/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;

static void
_expect (float actual, double expected,
         std::source_location where = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= 1e-6))
    {
      std::fprintf (stderr, "line %u: got %.9g, expected %.9g\n",
                    where.line (), actual, expected);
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
  constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };
  const memory_budget budget (2 * 1024 * 1024);
  const auto apply = [&] (const image_buffer &in,
                          ops::soften_settings settings, pixel_rect original)
    {
      input_facts facts{};
      facts.full = facts.active = original;
      auto context = cases::context_of (in);
      context.frame.facts = &facts;
      const auto op = present (bind_operation (operation_values (settings)));
      auto result = run_operation (in, op, context, device, budget);
      if (result.stats.target != device || result.pixels.grid () != in.grid ())
        throw std::runtime_error ("unexpected soften backend or grid");
      return result.pixels;
    };

  constexpr ops::soften_settings orton{ 100, 0, 1, 50 };
  auto swatch = image_buffer::allocate ({ 11, -5, 1, 1 }, rgba);
  const auto patch
      = [&] (std::array<float, 3> rgb, ops::soften_settings settings)
    {
      for (int c = 0; c < 3; ++c)
        swatch (11, -5, c) = rgb[c];
      swatch (11, -5, 3) = .8f;
      const auto output = apply (swatch, settings, swatch.bounds ());
      if (output (11, -5, 3) != swatch (11, -5, 3))
        throw std::runtime_error ("soften changed alpha");
      return output;
    };

  auto sample = patch ({ .3f, .15f, .1f }, orton);
  _expect (sample (11, -5, 0), .35);
  _expect (sample (11, -5, 1), .275);
  _expect (sample (11, -5, 2), .25);
  sample = patch ({ 2, 2, 2 }, orton);
  _expect (sample (11, -5, 0), 1.5);
  sample = patch ({ -.6f, -.3f, -.2f }, orton);
  _expect (sample (11, -5, 0), -.3);
  _expect (sample (11, -5, 2), -.1);
  // hsl(1/18, .6, .25) becomes hsl(1/18, .3, .125)
  sample = patch ({ .4f, .2f, .1f }, { 0, 50, -1, 100 });
  _expect (sample (11, -5, 0), .1625);
  _expect (sample (11, -5, 1), .1125);
  _expect (sample (11, -5, 2), .0875);
  sample = patch ({ 2, -.1f, .3f }, { 100, 0, 1, 0 });
  if (sample (11, -5, 0) != 2 || sample (11, -5, 1) != -.1f
      || sample (11, -5, 2) != .3f)
    return 1;

  const pixel_rect original{ 0, 0, 300, 400 };
  const pixel_rect bounds{ -33, 9, 67, 1 };
  const auto op = present (bind_operation (
      operation_values (ops::soften_settings{ 39, 0, 0, 100 })));
  input_facts facts{};
  facts.full = facts.active = original;
  for (double scale : { 1., .5 })
    {
      auto impulse = image_buffer::allocate (bounds, rgba, { scale });
      for (int x = -33; x <= 33; ++x)
        for (int c = 0; c < 4; ++c)
          impulse (x, 9, c) = c == 3 ? .8f : float (x == 0);
      const auto filtered = apply (impulse, { 39, 0, 0, 100 }, original);
      const int reach = scale == 1 ? 16 : 8;
      const operation_frame frame{ tag<space::input> (bounds), scale, &facts };
      const pixel_rect window
          = op.needs (frame, tag<space::output> (pixel_rect{ 0, 9, 1, 1 }));
      if (window != pixel_rect{ -reach, 9, 2 * reach + 1, 1 })
        return 2;
      // coefficients of (1 + x + ... + x^(2r))^8 divided by (2r+1)^8
      const double paths = scale == 1 ? 390625 : 6561;
      _expect (filtered (0, 9), (scale == 1 ? 38165 : 1107) / paths);
      _expect (filtered (reach, 9), 1 / paths);
      _expect (filtered (reach + 1, 9), 0);
      const auto part
          = apply (impulse.crop (window), { 39, 0, 0, 100 }, original);
      _expect (part (0, 9), filtered (0, 9));
    }

  const pixel_rect chart{ 0, 0, 128, 19 };
  auto rgb = image_buffer::allocate (chart, rgba);
  for (int y = 0; y < chart.height; ++y)
    for (int x = 0; x < chart.width; ++x)
      {
        rgb (x, y, 0) = x < 64 ? .3f : 2.f;
        rgb (x, y, 1) = x < 64 ? .15f : 2.f;
        rgb (x, y, 2) = x < 64 ? .1f : 2.f;
        rgb (x, y, 3) = .8f;
      }

  pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  edit image{};
  image.source = source.id ();
  const instance_id id{ 1 };
  const mask_id coverage{ 2 };
  image.stack = { { id, orton, true, coverage } };
  image.masks.emplace (coverage, mask{ id, .25f });
  if (*decode_edit (encode_edit (cases::valid (image))) != image)
    return 3;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  const auto request
      = capture_request (cases::valid (image), available, { chart });
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = chart;
  facts.working = image.working;
  const decoded_image decoded{ source.id (), facts, rgb };
  const auto whole = evaluate_photo (request, decoded);
  tile_stats stats;
  const auto tiled = evaluate_tiled (request, decoded, budget,
                                     { 23, 13, false, &stats, device });
  if (stats.tiles != 12 || stats.whole_frame
      || (device != backend::cpu && stats.device_tiles != stats.tiles))
    return 4;
  // module mix is .5, then the mask mixes that result by .25
  _expect (tiled.pixels (10, 7, 0), .3125);
  _expect (tiled.pixels (10, 7, 2), .1375);
  _expect (tiled.pixels (110, 7, 0), 1.875);
  for (int y = 0; y < chart.height; ++y)
    for (int x = 0; x < chart.width; ++x)
      {
        if (tiled.pixels (x, y, 3) != .8f)
          return 5;
        for (int c = 0; c < 3; ++c)
          _expect (tiled.pixels (x, y, c), whole.pixels (x, y, c));
      }

  auto invalid = operation_values (orton);
  invalid.fields.at ("brightness") = 2.01f;
  if (valid_operation (invalid))
    return 6;
  invalid.fields.at ("brightness") = -2.f;
  invalid.fields.at ("saturation") = -.01f;
  if (valid_operation (invalid))
    return 7;
}
