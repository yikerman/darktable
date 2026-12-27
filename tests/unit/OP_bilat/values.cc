/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/bilat/settings.h"
#include "ops/bilateral/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <format>
#include <source_location>

using namespace dt;
using ops::bilat_mode;
using ops::bilat_settings;

static void
_expect (float actual, float expected, float tolerance = 1e-4f,
         std::source_location source = std::source_location::current ())
{
  if (!(std::abs (actual - expected) < tolerance))
    throw std::runtime_error (
        std::format ("line {}: {} differs from {} by more than {}",
                     source.line (), actual, expected, tolerance));
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  constexpr sample_format lab{ color_model::lab, channel_role::alpha };
  constexpr pixel_rect frame{ -7, 13, 128, 128 };
  const memory_budget budget (16 * 1024 * 1024);
  auto input = image_buffer::allocate (frame, lab);
  const auto apply = [&] (const bilat_settings &p, const image_buffer &image)
    {
      const auto result = cases::apply (p, image, device, budget);
      if (result.stats.target != device
          || result.pixels.bounds () != image.bounds ()
          || result.pixels.format () != lab
          || result.pixels.grid () != image.grid ())
        throw std::runtime_error ("local contrast changed the image contract");
      return result.pixels;
    };
  for (int y = frame.y; y < frame.y + frame.height; ++y)
    for (int x = frame.x; x < frame.x + frame.width; ++x)
      {
        input (x, y) = x - frame.x < 64 ? 32 : 68;
        input (x, y, 1) = 4;
        input (x, y, 2) = -13;
        input (x, y, 3) = (x - frame.x + y - frame.y) / 256.f;
      }
  input (frame.x + 24, frame.y + 64) += 1;
  input (frame.x + 48, frame.y + 64) += 20;
  input (frame.x + 96, frame.y + 64) += 20;

  const bilat_settings lap{ .detail = 1.5f };
  const bilat_settings grid{
    .mode = bilat_mode::grid, .detail = 1.5f, .sigma_s = 8, .sigma_r = 20
  };
  // direct CPU probe of bilat.c:329 at 568e41788a, the retirement review's
  // edgesL fixture, with nonzero grid origin and independent alpha added
  constexpr std::array points{ 8, 24, 48, 63, 64, 96 };
  constexpr std::array reference_lap{ 31.1343f, 32.0896f, 56.4366f,
                                      30.5428f, 72.1862f, 97.6644f };
  constexpr std::array reference_grid{ 31.9998f, 33.4989f, 57.9641f,
                                       29.0964f, 70.8592f, 94.3859f };
  for (const auto &p : { lap, grid })
    {
      const auto out = apply (p, input);
      const auto &values
          = p.mode == bilat_mode::grid ? reference_grid : reference_lap;
      for (std::size_t i = 0; i < points.size (); ++i)
        {
          const float value = out (frame.x + points[i], frame.y + 64);
          std::printf ("%g ", double (value));
          _expect (value, values[i], .002f);
        }
      std::puts ("");
      for (int y = frame.y; y < frame.y + frame.height; ++y)
        for (int x = frame.x; x < frame.x + frame.width; ++x)
          for (int c = 1; c < 4; ++c)
            _expect (out (x, y, c), input (x, y, c));
    }

  const auto compare = [&] (const image_buffer &a, const image_buffer &b,
                            float tolerance = 1e-4f)
    {
      const auto r = a.bounds ();
      for (int y = r.y; y < r.y + r.height; ++y)
        for (int x = r.x; x < r.x + r.width; ++x)
          _expect (a (x, y), b (x, y), tolerance);
    };
  const auto identity
      = apply ({ .detail = 1, .sigma_s = 1, .sigma_r = 1 }, input);
  compare (identity, input);

  auto signal = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  for (int y = frame.y; y < frame.y + frame.height; ++y)
    for (int x = frame.x; x < frame.x + frame.width; ++x)
      for (int c = 0; c < 4; ++c)
        signal (x, y, c) = c == 3 ? 1 : input (x, y) / 100.f;
  const auto softened = cases::apply (
      ops::bilateral_settings{ 1.5, .5, .5, .5 }, signal, device, budget);
  if (!(softened.pixels (frame.x + 48, frame.y + 64) < .52f))
    return 1;

  const pixel_rect view{ 45, 65, 9, 13 };
  if (cases::needs (lap, frame, view) != frame
      || cases::needs (grid, frame, view) != pixel_rect{ 13, 33, 73, 77 }
      || cases::reach (grid, 128, 128, .5) != 16
      || cases::reach (grid, 128, 128, 2) != 32)
    return 2;
  const auto halo = cases::needs (grid, frame, view);
  const auto grid_tile
      = cases::apply (grid, input.crop (halo), device, budget, frame);
  compare (grid_tile.pixels.crop (view), apply (grid, input).crop (view),
           .002f);

  auto preview = image_buffer::allocate (frame, lab, { .5 });
  for (int y = frame.y; y < frame.y + frame.height; ++y)
    for (int x = frame.x; x < frame.x + frame.width; ++x)
      for (int c = 0; c < 4; ++c)
        preview (x, y, c) = input (x, y, c);
  auto scaled_grid = grid;
  scaled_grid.sigma_s /= 2;
  compare (apply (grid, preview), apply (scaled_grid, input));

  const auto base = apply (lap, input);
  compare (apply (lap, preview), base);
  auto p = lap;
  p.sigma_s = 2;
  const auto shadows = apply (p, input);
  p = lap;
  p.sigma_r = 2;
  const auto highlights = apply (p, input);
  p = lap;
  p.midtone = .05f;
  const auto midtones = apply (p, input);
  if (!(std::abs (shadows (56, 77) - base (56, 77)) > 1
        && std::abs (highlights (57, 77) - base (57, 77)) > 1
        && std::abs (midtones (57, 77) - base (57, 77)) > 1))
    return 3;

  auto flat = image_buffer::allocate ({ -11, 5, 39, 24 }, lab, { .5 });
  for (float light : { -12.f, 40.f, 160.f })
    {
      for (int y = 5; y < 29; ++y)
        for (int x = -11; x < 28; ++x)
          flat (x, y) = light;
      compare (apply (lap, flat), flat);
      if (light == 40)
        compare (apply (grid, flat), flat);
    }
  auto small = flat.crop ({ 0, 9, 3, 7 });
  compare (apply (lap, small), small);
  const auto memory = cases::scratch (lap, 128 * 128, frame);
  if (memory < 7 * 64 * 64 * sizeof (float))
    return 4;
  try
    {
      cases::apply (lap, input, backend::cpu, memory_budget (512));
      return 5;
    }
  catch (const std::bad_alloc &)
    {
    }

  for (const auto &mode : { lap, grid })
    {
      pinned_source source (std::array<std::uint8_t, 1>{ 1 });
      edit image{};
      image.source = source.id ();
      image.stack = { { instance_id{ 1 }, mode, true, mask_id{ 2 } } };
      image.masks.emplace (mask_id{ 2 }, mask{ instance_id{ 1 }, .5f });
      if (*decode_edit (encode_edit (cases::valid (image))) != image)
        return 6;
      revision_resources available;
      available.originals.emplace (source.id (), source);
      const auto request
          = capture_request (cases::valid (image), available, { frame });
      input_facts facts{};
      facts.decoder = image_decoder::tiff;
      facts.full = facts.active = frame;
      facts.working = image.working;
      auto rgb = image_buffer::allocate (
          frame, { color_model::rgb, channel_role::alpha });
      for (int y = frame.y; y < frame.y + frame.height; ++y)
        for (int x = frame.x; x < frame.x + frame.width; ++x)
          for (int c = 0; c < 4; ++c)
            rgb (x, y, c) = signal (x, y, c);
      const decoded_image original{ source.id (), facts, rgb };
      const auto whole = evaluate_photo (request, original);
      tile_stats stats;
      const auto tiled = evaluate_tiled (request, original, budget,
                                         { 31, 29, false, &stats, device });
      compare (whole.pixels, tiled.pixels);
      if (stats.whole_frame != (mode.mode == bilat_mode::laplacian)
          || (device != backend::cpu && stats.device_tiles != stats.tiles)
          || std::abs (whole.pixels (56, 77) - rgb (56, 77)) < .005f)
        return 7;
    }

  auto bad = grid;
  bad.sigma_s = 2;
  if (valid_operation (bad))
    return 8;
  bad = lap;
  bad.sigma_r = 3;
  if (valid_operation (bad))
    return 9;
}
