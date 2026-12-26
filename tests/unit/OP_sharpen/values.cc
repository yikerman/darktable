/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace dt;

static void
_expect (const image_buffer &image, int x, int y, int channel, double expected,
         double tolerance = 0)
{
  const float actual = image (x, y, channel);
  if (!(std::abs (actual - expected) <= tolerance))
    {
      std::fprintf (stderr, "(%d,%d) channel %d: got %.9g, expected %.9g\n", x,
                    y, channel, actual, expected);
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
  auto params = defaults ("sharpen");
  auto &radius = std::get<float> (params.fields.at ("radius"));
  auto &amount = std::get<float> (params.fields.at ("amount"));
  auto &threshold = std::get<float> (params.fields.at ("threshold"));
  const auto &spec = operation ("sharpen");
  if (radius != 2 || amount != .5f || threshold != .5f || spec.version () != 1
      || spec.presets.size () != 1
      || preset ("sharpen", spec.presets.front ()) != params)
    return 1;

  constexpr pixel_rect frame{ -9, 7, 37, 29 };
  constexpr sample_format lab{ color_model::lab, channel_role::alpha };
  const memory_budget budget (4 * 1024 * 1024);
  threshold = 2;
  for (const double scale : { 1., .5 })
    {
      const int support = scale == 1 ? 5 : 3;
      const double sigma = 2 * scale;
      auto input = image_buffer::allocate (frame, lab, { scale });
      for (int y = 7; y < 36; ++y)
        for (int x = -9; x < 28; ++x)
          {
            input (x, y, 0) = 32;
            input (x, y, 1) = -x;
            input (x, y, 2) = y;
            input (x, y, 3) = (x + 9) / 64.f;
          }
      input (1, 15) = 33;
      input (13, 19) = 52;
      input (16, 26) = -8;
      input (-9, 13) = 52;

      const auto result = cases::apply (params, input, device, budget);
      const auto &out = result.pixels;
      if (result.stats.target != device || out.bounds () != frame
          || out.grid () != input.grid () || out.format () != lab)
        return 2;
      _expect (out, 1, 15, 0, 33);
      if (!(out (13, 19) > 52 && out (16, 26) < -8))
        return 3;
      const auto weight = [=] (int dx, int dy)
        { return std::exp (-(dx * dx + dy * dy) / (2 * sigma * sigma)); };
      double total = 0;
      for (int dy = -support; dy <= support; ++dy)
        for (int dx = -support; dx <= support; ++dx)
          total += weight (dx, dy);
      for (int y = 7; y < 36; ++y)
        for (int x = -9; x < 28; ++x)
          {
            const auto center = input (x, y);
            const bool border = x < -9 + support || x >= 28 - support
                                || y < 7 + support || y >= 36 - support;
            if (border)
              _expect (out, x, y, 0, center);
            else
              {
                double mean = 0;
                for (int dy = -support; dy <= support; ++dy)
                  for (int dx = -support; dx <= support; ++dx)
                    mean += weight (dx, dy) * input (x + dx, y + dy);
                const double residual = center - mean / total;
                const double detail = std::copysign (
                    std::max (std::abs (residual) - 2, 0.), residual);
                _expect (out, x, y, 0, center + .5 * detail, 3e-5);
              }
            for (int c = 1; c < 4; ++c)
              _expect (out, x, y, c, input (x, y, c));
          }

      const pixel_rect window{ -8, 8, 24, 14 };
      const pixel_rect halo = cases::needs (params, frame, window, scale);
      if (halo != pixel_rect{ -9, 7, 25 + support, 15 + support })
        return 4;
      const auto tile
          = cases::apply (params, input.crop (halo), device, budget, frame);
      for (int y = 8; y < 22; ++y)
        for (int x = -8; x < 16; ++x)
          for (int c = 0; c < 4; ++c)
            _expect (tile.pixels, x, y, c, out (x, y, c), 3e-5);

      const auto strip = input.crop ({ -9, 7, 2 * support, 29 });
      const auto small = cases::apply (params, strip, device, budget);
      _expect (small.pixels, -9, 13, 0, 52);
      if (cases::scratch (params, 10, strip.bounds (), scale) != 0
          || cases::reach (params, 37, 29, scale) != support)
        return 5;
    }

  radius = 99;
  if (cases::reach (params, 37, 29, 1) != 12)
    return 6;
  const auto scratch = cases::scratch (params, 100, frame);
  if (scratch < (100 + 25) * sizeof (float))
    return 7;

  edit edited{};
  edited.source = pinned_source (std::array<std::uint8_t, 1>{ 1 }).id ();
  edited.stack = { { instance_id{ 1 }, params } };
  if (*decode_edit (encode_edit (cases::valid (edited))) != edited)
    return 8;
  radius = -1;
  if (valid_operation (params))
    return 9;
  radius = 99;
  amount = 0;
  if (cases::reach (params, 37, 29, 1) != 0)
    return 10;
}
