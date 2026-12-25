/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "runtime/operation.h"
#include "runtime/support.h"
#include "runtime/tiles.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;

static void
_expect (float got, double expected,
         std::source_location at = std::source_location::current ())
{
  if (!(std::abs (got - expected) < 1e-4))
    {
      std::fprintf (stderr, "line %u: got %.9g, expected %.9g\n", at.line (),
                    got, expected);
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
  auto params = defaults ("highpass");
  const memory_budget budget (4 * 1024 * 1024);
  const auto apply = [&] (const image_buffer &in)
    {
      auto result = run_operation (
          in, { params, in.bounds (), DT_COLORSPACE_LIN_REC709 }, device,
          budget);
      if (result.stats.target != device || result.pixels.grid () != in.grid ()
          || result.pixels.format () != lab)
        throw std::runtime_error ("unexpected highpass backend or grid");
      return result.pixels;
    };
  auto &sharpness = std::get<float> (params.fields.at ("sharpness"));
  auto &contrast = std::get<float> (params.fields.at ("contrast"));
  if (sharpness != 50 || contrast != 50
      || support_for (params, { 9, 7 }).radius != 64)
    return 1;

  auto line = image_buffer::allocate ({ -20, 7, 41, 1 }, lab, { .5 });
  for (int x = -20; x <= 20; ++x)
    {
      line (x, 7) = x == 0 ? 62 : 50;
      line (x, 7, 1) = -27;
      line (x, 7, 2) = 18;
      line (x, 7, 3) = (x + 20) / 40.f;
    }
  sharpness = 12;
  contrast = 40;
  if (required_input (params, line.bounds (), { 0, 7, 1, 1 }, .5)
          != pixel_rect{ -8, 7, 17, 1 }
      || support_for (params, { 9, 7 }).radius != 16)
    return 2;
  const auto impulse = apply (line);
  // a unit-radius box applied eight times has weights [x^k](1+x+x^2)^8 / 3^8
  constexpr int weights[]{ 1107, 1016, 784, 504, 266, 112, 36, 8, 1 };
  for (int x = -20; x <= 20; ++x)
    {
      const double weight
          = std::abs (x) <= 8 ? weights[std::abs (x)] / 6561. : 0.;
      _expect (impulse (x, 7), 50 + 18 * ((x == 0) - weight));
      if (impulse (x, 7, 1) != 0 || impulse (x, 7, 2) != 0)
        return 3;
      if (impulse (x, 7, 3) != line (x, 7, 3))
        return 4;
    }

  // at zero radius only the inverted channel is clipped to the Lab range
  sharpness = 5.24f;
  if (support_for (params, { 9, 7, 2 }).radius != 0)
    return 5;
  line (-20, 7) = -8;
  line (20, 7) = 104;
  const auto unblurred = apply (line);
  _expect (unblurred (-20, 7), 38);
  _expect (unblurred (20, 7), 56);
  _expect (unblurred (0, 7), 50);
  sharpness = 100;
  if (support_for (params, { 9, 7, 2 }).radius != 128)
    return 6;
  auto pair = line.crop ({ 0, 7, 2, 1 });
  contrast = 100;
  const auto blurred = apply (pair);
  _expect (blurred (0, 7), 72.5);
  _expect (blurred (1, 7), 27.5);
  contrast = 0;
  _expect (apply (pair) (0, 7), 50);
  const auto scratch = operation_scratch (params, 2, { 2, 1 });
  if (!scratch)
    return 7;
  try
    {
      run_operation (
          pair, { params, pair.bounds (), DT_COLORSPACE_LIN_REC709 },
          backend::cpu, memory_budget (scratch + 8 * sizeof (float) - 1));
      return 8;
    }
  catch (const std::bad_alloc &)
    {
    }

  sharpness = 5.25f;
  contrast = 65;
  constexpr pixel_rect frame{ 0, 0, 41, 29 };
  auto rgb = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      {
        for (int c = 0; c < 3; ++c)
          rgb (x, y, c) = x == 17 && y == 13 ? .8f : .15f;
        rgb (x, y, 3) = .375f;
      }
  pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  edit image{};
  image.source = source.id ();
  image.stack = { { instance_id{ 1 }, params, true, mask_id{ 2 } } };
  image.masks.emplace (mask_id{ 2 }, mask{ instance_id{ 1 }, .5f });
  if (decode_edit (encode_edit (image)) != image)
    return 9;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  const auto request = capture_request (std::make_shared<const edit> (image),
                                        available, { frame });
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = frame;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, rgb };
  const auto expected = evaluate_photo (request, original);
  tile_stats stats;
  const auto tiled = evaluate_tiled (request, original, budget,
                                     { 17, 13, false, &stats, device });
  if (stats.tiles != 9 || stats.max_input_pixels > 33 * 29 || stats.whole_frame
      || (device != backend::cpu && stats.device_tiles != stats.tiles))
    return 10;
  if (!(tiled.pixels (16, 13) < tiled.pixels (0, 0)
        && tiled.pixels (17, 13) > rgb (17, 13)))
    return 11;
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      for (int c = 0; c < 4; ++c)
        _expect (tiled.pixels (x, y, c), expected.pixels (x, y, c));
  sharpness = -1;
  try
    {
      apply (pair);
      return 12;
    }
  catch (const std::invalid_argument &)
    {
    }
}
