/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/censorize/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;
using dt::ops::censorize_settings;

static void
_expect (double actual, double expected,
         std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected)
        <= 3e-6 * std::max (1., std::abs (expected))))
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
  constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };
  const memory_budget budget (2 * 1024 * 1024);
  const auto apply = [&] (const censorize_settings &p, const image_buffer &in,
                          std::optional<pixel_rect> frame = {})
    {
      auto out = cases::apply (p, in, device, budget, frame);
      if (out.stats.target != device || out.pixels.grid () != in.grid ())
        throw std::runtime_error ("unexpected censorize backend or grid");
      return out.pixels;
    };

  const auto p = defaults ("censorize").as<censorize_settings> ();
  if (p.radius_1 != 0 || p.pixelate != 0 || p.radius_2 != 0 || p.noise != 0)
    return 1;
  for (auto key : { "radius_1", "pixelate", "radius_2", "noise" })
    {
      auto invalid = defaults ("censorize");
      invalid.fields.at (key) = -1.f;
      if (valid_operation (invalid))
        return 2;
      invalid.fields.at (key) = 501.f;
      if (valid_operation (invalid))
        return 3;
    }

  for (const auto &[width, expected] :
       { std::pair{ 9, std::array{ 2., 6., 6. } },
         std::pair{ 10, std::array{ 2., 6., 8.6 } } })
    {
      const pixel_rect bounds{ -13, 7, width, 3 };
      const censorize_settings blocks{ .pixelate = 4.75 };
      auto stripes = image_buffer::allocate (bounds, rgba, { .5 });
      for (int y = 7; y < 10; ++y)
        for (int i = 0; i < width; ++i)
          {
            stripes (bounds.x + i, y, 0) = i;
            stripes (bounds.x + i, y, 1) = -i;
            stripes (bounds.x + i, y, 2) = 2 * i;
            stripes (bounds.x + i, y, 3) = .0625f * i;
          }
      const auto out = apply (blocks, stripes);
      if (cases::reach (blocks, 1000, 10, .5) != 4)
        return 4;
      // width nine shares its last sample with the preceding 4x4 block.
      // width ten has two samples in the final block: (8+9+9+8+9)/5
      for (int y = 7; y < 10; ++y)
        for (int i = 0; i < width; ++i)
          {
            const double mean = expected[i / 4];
            _expect (out (bounds.x + i, y, 0), mean);
            _expect (out (bounds.x + i, y, 1), -mean);
            _expect (out (bounds.x + i, y, 2), 2 * mean);
            _expect (out (bounds.x + i, y, 3), .0625 * i);
          }
    }

  auto singleton = image_buffer::allocate ({ -4, 7, 1, 1 }, rgba);
  for (int c = 0; c < 4; ++c)
    singleton (-4, 7, c) = c - 1.f;
  const auto block = apply ({ .pixelate = 500 }, singleton);
  for (int c = 0; c < 4; ++c)
    _expect (block (-4, 7, c), singleton (-4, 7, c));

  const pixel_rect row{ -31, 17, 61, 1 };
  auto impulse = image_buffer::allocate (row, rgba);
  for (int x = row.x; x < row.x + row.width; ++x)
    {
      impulse (x, row.y, 0) = x == 0 ? 1.f : 0.f;
      impulse (x, row.y, 1) = -1;
      impulse (x, row.y, 2) = 2;
      impulse (x, row.y, 3) = x == 0 ? 1.f : .25f;
    }

  const double alpha = 1.695 / 2., e = std::exp (-alpha);
  const double peak = (1 - e) * (1 - e) / (1 + 2 * alpha * e - e * e);
  for (const auto blur : { censorize_settings{ .radius_1 = 2 },
                           censorize_settings{ .radius_2 = 2 } })
    {
      if (cases::needs (blur, row, { 0, row.y, 1, 1 }) != row)
        return 5;
      const auto out = apply (blur, impulse);
      for (int x = -4; x <= 4; ++x)
        {
          // order-zero Deriche impulse response from common/gaussian.c
          _expect (out (x, row.y, 0), peak * (1 + alpha * std::abs (x))
                                          * std::pow (e, std::abs (x)));
          _expect (out (x, row.y, 1), 0);
          _expect (out (x, row.y, 2), 2);
          _expect (out (x, row.y, 3), impulse (x, row.y, 3));
        }
    }

  const auto mixed = apply (
      { .radius_1 = 2, .pixelate = 2, .radius_2 = 5, .noise = .25 }, impulse);
  const auto first = apply ({ .radius_1 = 2 }, impulse);
  const auto second = apply ({ .pixelate = 2 }, first);
  const auto third = apply ({ .radius_2 = 5 }, second);
  const auto last = apply ({ .noise = .25 }, third);
  for (int x = row.x; x < row.x + row.width; ++x)
    for (int c = 0; c < 4; ++c)
      _expect (mixed (x, row.y, c), last (x, row.y, c));

  const pixel_rect bounds{ -17, 11, 47, 21 };
  for (double scale : { .5, 1., 2. })
    {
      auto flat = image_buffer::allocate (bounds, rgba, { scale });
      for (int y = 11; y < 32; ++y)
        for (int x = -17; x < 30; ++x)
          {
            flat (x, y, 0) = 2.f;
            flat (x, y, 1) = x == 29 ? 0.f : 1.f;
            flat (x, y, 2) = -1.f;
            flat (x, y, 3) = .5f;
          }
      const auto noisy = apply ({ .noise = .5 }, flat);
      // Box-Muller values from the pinned noise_generator.h with seed
      // pairs (1,3), (2,6), (1,4) and fixed words splitmix32(1337/666)
      const double amplitude = .5 * std::min (scale, 1.);
      _expect (noisy (-17, 11, 1), 1 - amplitude * .2179354645);
      _expect (noisy (-16, 11, 0), 2 * (1 + amplitude * .8838836070));
      _expect (noisy (-17, 12, 1), 1 + amplitude * 2.0554940445);
      _expect (noisy (-17, 11, 2), 0);
      _expect (noisy (29, 11, 0), 0);
      _expect (noisy (29, 11, 3), .5);

      for (int y = 11; y < 32; ++y)
        for (int x = -17; x < 30; ++x)
          flat (x, y, 0) += (x + 17) / 47.f + (y - 11) / 21.f;
      const censorize_settings blocks{ .pixelate = 3, .noise = .5 };
      const auto whole = apply (blocks, flat);
      for (const pixel_rect window :
           { pixel_rect{ 1, 14, 8, 7 }, pixel_rect{ 24, 26, 6, 6 } })
        {
          const auto area = cases::needs (blocks, bounds, window, scale);
          if (area == bounds)
            return 6;
          const auto tile = apply (blocks, flat.crop (area), bounds);
          for (int y = window.y; y < window.y + window.height; ++y)
            for (int x = window.x; x < window.x + window.width; ++x)
              for (int c = 0; c < 4; ++c)
                _expect (tile (x, y, c), whole (x, y, c));
        }
    }

  edit image{};
  image.stack = { { instance_id{ 1 }, censorize_settings{ .radius_1 = 7,
                                                          .pixelate = 13,
                                                          .radius_2 = 150,
                                                          .noise = .137f } } };
  if (*decode_edit (encode_edit (cases::valid (image))) != image)
    return 7;
}
