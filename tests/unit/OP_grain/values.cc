/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/grain/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <source_location>

using namespace dt;

static void
_expect (bool matches,
         std::source_location at = std::source_location::current ())
{
  if (!matches)
    {
      std::fprintf (stderr, "grain check failed at line %u\n", at.line ());
      std::abort ();
    }
}

static float
_difference (const image_buffer &a, const image_buffer &b)
{
  _expect (a.bounds () == b.bounds () && a.grid () == b.grid ());
  float largest = 0;
  const auto bounds = a.bounds ();
  for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
    for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        {
          const auto difference = std::abs (a (x, y, c) - b (x, y, c));
          _expect (std::isfinite (difference));
          largest = std::max (largest, difference);
        }
  return largest;
}

int
main (int argc, char **argv)
{
  const cases::profile profile;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (16 * 1024 * 1024);
  const auto &spec = operation ("grain");
  auto settings = defaults ("grain").as<ops::grain_settings> ();
  _expect (spec.version () == 1 && spec.order == 65 && spec.presets.empty ()
           && spec.model == color_model::lab);
  _expect (settings.seed == -1 && settings.scale == float (1600. / 213.2)
           && settings.strength == 25 && settings.midtones_bias == 100);

  // 568e41788a:src/iop/grain.c:135-400, with coordinates and noise averaging
  // from 488-518 and a fixed phase seed to make the comparison independent of
  // the region used to request each sample
  constexpr struct
  {
    int x, y, seed;
    float scale, iso, strength, bias, lightness, expected;
  } samples[]{
    { 0, 0, 0, 1, 1600, 25, 100, 50, 46.053978f },
    { 17, 13, 0, 1, 1600, 25, 100, 50, 50.597237f },
    { 93, 77, 9, 1, 1250, 64, 31, 15, 13.308191f },
    { 59, 21, 16, 1, 20, 100, 0, 80, 83.110428f },
    { 4, 8, 57, .5f, 6400, 100, 100, -7, -6.998389f },
    { 29, 12, 0, .5f, 6400, 100, 100, 105, 104.999779f },
    { 51, 16, 7, .5f, 3200, 75, 22, 50, 51.484043f },
  };
  for (const auto &v : samples)
    {
      const int width = int (192 * v.scale), height = int (128 * v.scale);
      const double offset = .5 - .5 / v.scale;
      auto input = image_buffer::allocate (
          { v.x, v.y, 1, 1 }, { color_model::lab, channel_role::alpha },
          { v.scale, offset, offset });
      input (v.x, v.y, 0) = v.lightness;
      input (v.x, v.y, 1) = -10;
      input (v.x, v.y, 2) = 20;
      input (v.x, v.y, 3) = .375f;
      settings = { float (v.iso / 213.2), v.strength, v.bias, v.seed };
      const auto result = cases::apply (settings, input, device, budget,
                                        pixel_rect{ 0, 0, width, height });
      _expect (result.stats.target == device && result.stats.retry_code == 0
               && result.pixels.grid () == input.grid ());
      constexpr float tolerance = .002f;
      const float got = result.pixels (v.x, v.y);
      if (!(std::abs (got - v.expected) < tolerance))
        std::fprintf (stderr, "at %d,%d: got %g, expected %g\n", v.x, v.y, got,
                      v.expected);
      _expect (std::abs (got - v.expected) < tolerance);
      for (int c = 1; c < 4; ++c)
        _expect (result.pixels (v.x, v.y, c) == input (v.x, v.y, c));

      settings.strength = 0;
      _expect (cases::apply (settings, input, device, memory_budget (0))
                   .pixels (v.x, v.y, 0)
               == v.lightness);
    }

  constexpr pixel_rect bounds{ 0, 0, 192, 128 };
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      {
        for (int c = 0; c < 3; ++c)
          rgb (x, y, c) = .25f;
        rgb (x, y, 3) = .5f;
      }

  // the two digests select 9 and 16, respectively, at a width of 192
  const auto first_path = profile.output / "frame-01";
  const auto next_path = profile.output / "frame-02";
  const auto renamed_path = profile.output / "renamed";
  std::ofstream (first_path) << "photo one";
  std::ofstream (next_path) << "photo two";
  const auto first = pinned_source::read (first_path).value ();
  const auto next = pinned_source::read (next_path).value ();
  std::filesystem::rename (first_path, renamed_path);
  const auto renamed = pinned_source::read (renamed_path).value ();
  _expect (first.id () == renamed.id () && first.id () != next.id ());
  settings = {};

  // the first digest selects seed 15 at 103 pixels. a rounded 52-pixel proxy
  // must keep that phase even though dividing its width by .5 gives 104
  input_facts odd{};
  odd.active = { 0, 0, 103, 64 };
  for (double scale : { 1., .5 })
    {
      const pixel_rect sampled{ 0, 0,
                                int (std::ceil (odd.active.width * scale)),
                                int (odd.active.height * scale) };
      auto input = image_buffer::allocate (
          { 10, 4, 9, 7 }, { color_model::lab, channel_role::alpha },
          { scale });
      for (int y = 4; y < 11; ++y)
        for (int x = 10; x < 19; ++x)
          for (int c = 0; c < 4; ++c)
            input (x, y, c) = c == 0 ? 50.f : 0.f;
      auto context = cases::context_of (input, sampled);
      context.frame.facts = &odd;
      context.source = first.id ();
      const auto apply = [&] (ops::grain_settings params)
        {
          return run_operation (input, present (bind_operation (params)),
                                context, device, budget)
              .pixels;
        };
      auto explicit_phase = settings;
      explicit_phase.seed = 15;
      _expect (_difference (apply (settings), apply (explicit_phase)) < 2e-5f);
    }

  const auto render
      = [&] (const pinned_source &source, double scale, int width, int seed)
    {
      settings.seed = seed;
      edit image;
      image.source = source.id ();
      image.stack = { { instance_id{ 1 }, settings } };
      const auto encoded = encode_edit (cases::valid (image));
      const auto decoded = decode_edit (encoded);
      _expect (*decoded == image && encode_edit (decoded) == encoded);
      _expect (decoded->stack.front ().params.as<ops::grain_settings> ().seed
               == seed);
      revision_resources available;
      available.originals.emplace (source.id (), source);
      const auto request = capture_request (
          decoded, available,
          { { 0, 0, int (bounds.width * scale), int (bounds.height * scale) },
            { scale } });
      input_facts facts{};
      facts.decoder = image_decoder::tiff;
      facts.full = facts.active = bounds;
      facts.working = image.working;
      const decoded_image original{ source.id (), facts, rgb };
      tile_stats stats;
      const auto result = evaluate_tiled (
          request, original, budget, { width, 23, false, &stats, device });
      _expect (
          stats.tiles > 1 && !stats.whole_frame
          && (device == backend::cpu || stats.device_tiles == stats.tiles));
      return result.pixels;
    };

  for (double scale : { 1., .5 })
    {
      const auto reference = render (first, scale, 43, -1);
      _expect (_difference (reference, render (first, scale, 31, -1)) < 2e-5f);
      _expect (_difference (reference, render (renamed, scale, 31, -1))
               < 2e-5f);
      _expect (_difference (reference, render (next, scale, 31, -1)) > .001f);
      _expect (_difference (reference, render (next, scale, 31, 9)) < 2e-5f);
      _expect (_difference (render (next, scale, 31, -1),
                            render (first, scale, 43, 16))
               < 2e-5f);
    }

  settings.seed = -2;
  _expect (!valid_operation (settings));
  settings.seed = 0;
  settings.scale = 0;
  _expect (!valid_operation (settings));
}
