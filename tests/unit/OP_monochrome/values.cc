/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "runtime/operation.h"
#include "runtime/support.h"
#include "runtime/tiles.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;

static void
_near (float actual, double reference, double eps = .00002,
       std::source_location site = std::source_location::current ())
{
  if (!(std::abs (actual - reference) <= eps))
    {
      std::fprintf (stderr, "line %u: got %.9g, expected %.9g\n", site.line (),
                    actual, reference);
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
  const memory_budget budget (24 * 1024 * 1024);
  const auto &spec = operation ("monochrome");
  auto p = preset (spec.name, spec.presets.at (0));
  if (p.get ("a") != 32 || p.get ("b") != 64 || p.get ("size") != 2.3f
      || p.get ("highlights") != 0)
    return 1;
  const pixel_rect strip{ -9, 12, 81, 9 };
  constexpr sample_format lab{ color_model::lab, channel_role::alpha };
  auto input = image_buffer::allocate (strip, lab, { .05 });
  const auto apply = [&]
    {
      const auto actual = run_operation (input, cases::context_of (p, input),
                                         device, budget);
      if (actual.stats.target != device || actual.stats.submitted != 1
          || actual.pixels.grid () != input.grid ())
        throw std::runtime_error ("unexpected monochrome execution");
      return actual.pixels;
    };

  // flat chroma within four cells has zero bilateral derivative at its own
  // range coordinate weights from the quantized response in
  // src/common/math.h:469 at distances 0, 64, ... 256
  constexpr double weight[2][5]{
    { 1, .6602134705, .4102153778, .4102153778, .4102153778 },
    { 1, .9787635803, .9150543213, .8088722229, .6602134705 }
  };
  constexpr float lightness[]{ -10, 30, 60, 80, 140 };
  constexpr double envelope[]{ 0, .75, 1, .5, 0 };
  for (int y = strip.y; y < strip.y + strip.height; ++y)
    for (int x = 0; x < strip.width; ++x)
      {
        input (strip.x + x, y, 0) = lightness[(y - strip.y) % 5];
        input (strip.x + x, y, 1) = 32 + 64 * (x / 9 - 4);
        input (strip.x + x, y, 2) = 64;
        input (strip.x + x, y, 3) = x / 128.f;
      }
  for (int width : { 0, 1 })
    {
      p.fields.at ("size") = width ? 2.f : .5f;
      for (float h : { 0.f, .5f, 1.f })
        {
          p.fields.at ("highlights") = h;
          const auto out = apply ();
          for (int i = -4; i <= 4; ++i)
            for (int j = 0; j < 5; ++j)
              {
                const int x = strip.x + 9 * (i + 4) + 4, y = strip.y + j;
                const double mix = 1 - h * (1 - envelope[j]);
                _near (out (x, y, 0),
                       lightness[j]
                           * (1 + mix * (weight[width][std::abs (i)] - 1)),
                       .00006);
                if (out (x, y, 1) != 0 || out (x, y, 2) != 0
                    || out (x, y, 3) != input (x, y, 3))
                  return 2;
              }
        }
    }
  if (cases::reach (p, 200, 100, 1.5) != 80
      || cases::needs (p, { 0, 0, 200, 100 }, { 50, 50, 1, 1 }, .5)
             != pixel_rect{ 10, 10, 81, 81 })
    return 3;
  const auto scratch
      = operation_scratch (p, 81 * 9, cases::frame_of (strip, .05));
  try
    {
      run_operation (
          input, cases::context_of (p, input), backend::cpu,
          memory_budget (scratch + 81 * 9 * 4 * sizeof (float) - 1));
      return 4;
    }
  catch (const std::bad_alloc &)
    {
    }

  constexpr pixel_rect frame{ -31, 7, 251, 198 };
  auto rgb = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  for (int y = 7; y < 205; ++y)
    for (int x = -31; x < 220; ++x)
      {
        rgb (x, y, 0) = x > 57 ? 1.5f : .1f;
        rgb (x, y, 1) = y > 93 ? .8f : .05f;
        rgb (x, y, 2) = x + y > 160 ? .03f : .41f;
        rgb (x, y, 3) = .625f;
      }
  const pinned_source source (std::array<std::uint8_t, 1>{ 7 });
  edit image{};
  image.source = source.id ();
  p.fields.at ("size") = .75f;
  p.fields.at ("highlights") = .35f;
  image.stack = { { instance_id{ 1 }, p, true, mask_id{ 2 } } };
  image.masks.emplace (mask_id{ 2 }, mask{ instance_id{ 1 }, .5f });
  if (decode_edit (encode_edit (image)) != image)
    return 5;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = frame;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, rgb };
  const auto request = capture_request (std::make_shared<const edit> (image),
                                        available, { frame });
  const auto reference = evaluate_photo (request, original);
  tile_stats stats;
  const auto tiled = evaluate_tiled (request, original, budget,
                                     { 63, 68, false, &stats, device });
  if (stats.whole_frame || stats.tiles != 12
      || stats.max_input_pixels >= 251 * 198
      || (device != backend::cpu && stats.device_tiles != stats.tiles))
    return 6;
  for (int y = 7; y < 205; ++y)
    for (int x = -31; x < 220; ++x)
      for (int c = 0; c < 4; ++c)
        _near (tiled.pixels (x, y, c), reference.pixels (x, y, c), .00008);
  p.fields.at ("size") = 0.f;
  try
    {
      apply ();
      return 7;
    }
  catch (const std::invalid_argument &)
    {
    }
}
