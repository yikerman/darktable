/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/contrastntexture/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <format>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_expect (float actual, float expected, float tolerance = 2e-5f,
         std::source_location where = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= tolerance))
    throw std::runtime_error (std::format ("line {} expected {}, got {}",
                                           where.line (), expected, actual));
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (32 * 1024 * 1024);
  constexpr pixel_rect frame{ -7, 13, 128, 128 };
  constexpr sample_format rgb{ color_model::rgb, channel_role::alpha };
  auto input = image_buffer::allocate (frame, rgb);
  constexpr std::array<std::array<float, 3>, 8> stripes{
    { { 0, 0, 0 },
      { .0001f, .0002f, .0003f },
      { .004f, .002f, .001f },
      { .018f, .02f, .01f },
      { 1, 0, 0 },
      { 0, 2, 0 },
      { 0, 0, 4 },
      { .75f, -.5f, .25f } }
  };
  for (int y = 0; y < 128; ++y)
    for (int x = 0; x < 128; ++x)
      {
        for (int c = 0; c < 3; ++c)
          input (frame.x + x, frame.y + y, c) = stripes[x / 16][c];
        input (frame.x + x, frame.y + y, 3) = .75f;
      }
  const auto apply
      = [&] (const contrastntexture_settings &p, const image_buffer &image)
    {
      auto result = cases::apply (p, image, device, budget);
      if (result.stats.target != device
          || result.pixels.bounds () != image.bounds ()
          || result.pixels.format () != rgb
          || result.pixels.grid () != image.grid ())
        throw std::runtime_error ("unexpected device or frame");
      return result.pixels;
    };

  const auto neutral = apply ({}, input);
  for (int y = frame.y; y < frame.y + 128; ++y)
    for (int x = frame.x; x < frame.x + 128; ++x)
      for (int c = 0; c < 4; ++c)
        _expect (neutral (x, y, c), input (x, y, c), 0);

  contrastntexture_settings p{ .base_detail_level = 3,
                               .gain_coarse = .8f,
                               .gain_medium = .25f,
                               .gain_fine = -.56f,
                               .halo_control = -1,
                               .noise_bias = 0 };
  const auto clean = apply (p, input);
  p.noise_bias = .2f;
  const auto noisy = apply (p, input);
  const auto tones
      = apply ({ .gain_highlights = -1.5f, .gain_shadows = .75f }, input);
  // CPU process at 568e41788a src/iop/contrastntexture.c:442, row 64
  struct sample
  {
    int x, c;
    float clean, noisy, tones;
  };
  for (const auto &s :
       std::array{ sample{ 0, 0, 0, 0, 0 },
                   sample{ 31, 2, .00029985825f, .00029960528f, .0025676277f },
                   sample{ 47, 0, .003784027f, .0039388263f, .019313512f },
                   sample{ 63, 1, .019203896f, .019256983f, .05041508f },
                   sample{ 64, 0, 1.0442814f, 1.0361465f, .51107848f },
                   sample{ 80, 1, 1.959855f, 1.97577f, .69341183f },
                   sample{ 111, 2, 4.2064829f, 4.1739826f, .88229316f },
                   sample{ 112, 1, -.48070925f, -.48695222f, -.22160959f } })
    {
      const int x = frame.x + s.x, y = frame.y + 64;
      _expect (clean (x, y, s.c), s.clean, std::abs (s.clean) * .0002f);
      _expect (noisy (x, y, s.c), s.noisy, std::abs (s.noisy) * .0002f);
      _expect (tones (x, y, s.c), s.tones, std::abs (s.tones) * .0002f);
      _expect (noisy (x, y, 3), .75f, 0);
    }

  const pixel_rect part{ 20, 20, 8, 6 };
  if (cases::needs (p, frame, part) != frame)
    return 1;
  try
    {
      cases::apply (p, input.crop (part), device, budget, frame);
      return 2;
    }
  catch (const std::invalid_argument &)
    {
    }

  // below two pixels the surviving level belongs entirely to fine details
  const texture_pyramid tiny (1, 5);
  _expect (tiny.gain (0, p, nullptr), p.gain_fine);
  const texture_pyramid full (128, 2), half (64, 2, .5);
  if (full.last != 5 || half.last != 4)
    return 3;
  for (int i = 0; i <= half.last; ++i)
    {
      _expect (half.gain (i, p, nullptr), full.gain (i, p, nullptr));
      _expect (half.noise (i, .2f), std::ldexp (.2f, i - 4));
    }

  for (auto band : { texture_band::coarse, texture_band::medium,
                     texture_band::fine, texture_band::lowpass })
    {
      const typed_settings view (contrastntexture_view{ band });
      auto context = cases::context_of (input);
      context.view = &view;
      const auto result = run_operation (input, present (bind_operation (p)),
                                         context, device, budget);
      const auto &mask = result.pixels;
      if (result.stats.target != device)
        return 4;
      if (band == texture_band::lowpass)
        {
          if (!(mask (20, 50, 2) > mask (20, 50, 0)
                && mask (90, 50, 0) > mask (90, 50, 2)))
            return 5;
        }
      else
        {
          float light = 0, dark = 1;
          for (int x = frame.x; x < frame.x + 128; ++x)
            {
              const float value = mask (x, 50);
              _expect (mask (x, 50, 1), value, 0);
              _expect (mask (x, 50, 2), value, 0);
              light = std::max (light, value);
              dark = std::min (dark, value);
            }
          if (!(0 <= dark && dark < .5f && light > .5f && light <= 1))
            return 6;
        }
    }
  auto bright = image_buffer::allocate ({ 0, 0, 1, 1 }, rgb);
  bright (0, 0) = 8;
  bright (0, 0, 1) = 4;
  bright (0, 0, 2) = -2;
  bright (0, 0, 3) = .25f;
  const auto over = apply ({ .gain_highlights = 5 }, bright);
  _expect (over (0, 0) / std::numeric_limits<float>::max (), 1);
  _expect (over (0, 0, 1) / over (0, 0), .5f);
  _expect (over (0, 0, 2) / over (0, 0), -.25f);
  _expect (over (0, 0, 3), .25f, 0);

  const pinned_source source (std::array<std::uint8_t, 1>{ 3 });
  revision_resources available;
  available.originals.emplace (source.id (), source);
  edit image{};
  image.source = source.id ();
  image.stack = { { { 1 }, p } };
  input_facts facts{};
  facts.full = facts.active = frame;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, input };
  const auto valid = cases::valid (image);
  if (*decode_edit (encode_edit (valid)) != image)
    return 7;
  const auto request = capture_request (valid, available, { part });
  tile_stats stats;
  const auto tiled = evaluate_tiled (request, original, budget,
                                     { 3, 3, false, &stats, device });
  if (!stats.whole_frame || tiled.pixels.bounds () != part)
    return 8;
  for (int y = part.y; y < part.y + part.height; ++y)
    for (int x = part.x; x < part.x + part.width; ++x)
      for (int c = 0; c < 4; ++c)
        _expect (tiled.pixels (x, y, c), noisy (x, y, c));
}
