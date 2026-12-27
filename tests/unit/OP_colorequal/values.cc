/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorequal/readings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <source_location>

using namespace dt;
using namespace dt::ops;
using s = colorequal_settings;
using rgb = std::array<float, 3>;

static void
_check (bool holds,
        std::source_location where = std::source_location::current ())
{
  if (!holds)
    {
      std::fprintf (stderr, "color equalizer failure at line %u\n",
                    where.line ());
      std::abort ();
    }
}

static void
_settings ()
{
  const auto &spec = operation (s::name);
  _check (spec.presets.size () == 4 && spec.fields.size () == 32
          && defaults (spec.name).as<s> () == s{});
  edit e{};
  for (const auto &entry : spec.presets)
    {
      const auto saved = preset (spec.name, entry);
      e.stack = { { instance_id{ 1 }, saved } };
      _check (*decode_edit (encode_edit (cases::valid (e))) == e);
    }
  s p{ .hue_shift = -20 };
  // node 4 is exactly +/-pi in UCS, sample the two neighboring bins
  p.curves[0][4] = 90;
  for (float softness : { .05f, 1.f, 2.f })
    {
      p.smoothing_hue = softness;
      const auto table = p.interpolate (0);
      _check (std::abs (table[0] - std::numbers::pi_v<float> / 2) < 1e-5f);
      for (int i = 1; i <= 256; ++i)
        _check (std::abs (table[i] - table[512 - i]) < 1e-5f);
      for (int i = 1; i < 8; ++i)
        _check (std::abs (table[64 * i]) < 1e-5f);
    }
  p.adjust (1, 340, 1, true);
  _check (p.curves[1][0] == .01f && p.curves[1][1] == p.curves[1][7]
          && p.curves[1][3] == 0.f);
  p.adjust (0, 160, 100, false);
  _check (p.curves[0][4] == -170);
  _check (!valid_operation (s{ .param_size = 129 })
          && !valid_operation (s{ .smoothing_hue = 0 }));
  p.curves[1][1] = 1.01f;
  _check (!valid_operation (p));
}

int
main (int argc, char **argv)
{
  _settings ();
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (16 * 1024 * 1024);
  const pixel_rect frame{ -5, 3, 128, 128 }, window{ 0, 5, 1, 2 };
  _check (cases::needs (s{}, frame, window) == frame);
  _check (cases::needs (s{ .use_filter = false }, frame, window) == window);
  auto input = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  constexpr std::array samples{
    rgb{ 1, .04, .01 },  rgb{ .03, .75, .09 },
    rgb{ .06, .2, 1.4 }, rgb{ .1845, .1845, .1845 },
    rgb{ 0, 0, 0 },      rgb{ -.1, .01, .3 },
    rgb{ 1, 1, 1 },      rgb{ 3, 1, 2 }
  };
  for (int y = 3; y < 131; ++y)
    for (int x = 0; x < 128; ++x)
      for (int c = 0; c < 4; ++c)
        input (x - 5, y, c) = c == 3 ? .6f : samples[x % 8][c];
  // 568e41788a src/iop/colorequal.c:992 on the repeated stripe above.
  // the last pair reduces both chromaticity and effect grids
  constexpr std::array reference{
    std::array{ rgb{ .965488, .051772, .023724 },
                rgb{ .024050, .819684, .211316 },
                rgb{ .071643, .192086, 1.423832 } },
    std::array{ rgb{ .595792, .157170, .098968 },
                rgb{ .680149, .509525, .579082 },
                rgb{ .174828, .238108, .503964 } },
    std::array{ rgb{ .963197, .059662, .028149 },
                rgb{ .006157, .853195, .466623 },
                rgb{ .060149, .200542, 1.395182 } },
    std::array{ rgb{ .566739, .209556, .119055 },
                rgb{ .523391, .517447, .568759 },
                rgb{ .144953, .227468, .451379 } },
    std::array{ rgb{ .560246, .181560, .089406 },
                rgb{ 1.161936, .412891, .246761 },
                rgb{ .470164, .183310, .127740 } },
    std::array{ rgb{ .572473, .230478, .091704 },
                rgb{ .924730, .407158, .210123 },
                rgb{ .353215, .170029, .106499 } }
  };
  for (int i = 0; i < 6; ++i)
    {
      const auto work = (i == 2 || i == 3 || i == 5)
                            ? DT_COLORSPACE_LIN_REC2020
                            : DT_COLORSPACE_LIN_REC709;
      auto context = cases::context_of (input, {}, work);
      s p{ .hue_shift = -20,
           .white_level = 1.1f,
           .use_filter = bool (i % 2),
           .threshold = .15f,
           .contrast = -.3f };
      p.curves[0][4] = 38;
      p.curves[1][5] = -.15f;
      p.curves[2][3] = .03f;
      if (i >= 4)
        {
          p = { .chroma_size = 9, .param_size = 17 };
          p.curves[0][0] = 15;
          p.curves[0][4] = -18;
          p.curves[2][0] = .05f;
        }
      const auto op = present (bind_operation (p));
      auto [out, stats] = run_operation (input, op, context, target, budget);
      _check (stats.target == target && !stats.retry_code);
      float error = 0;
      for (int x = 0; x < 3; ++x)
        {
          _check (out (x - 5, 3, 3) == .6f);
          for (int c = 0; c < 3; ++c)
            error = std::max (
                error, std::abs (out (x - 5, 3, c) - reference[i][x][c]));
        }
      std::fprintf (stderr, "case %d max absolute error %.8g\n", i, error);
      _check (error < (target == backend::cpu ? .0001f : .001f));
    }

  // a Rec.709 pair on opposite sides of atan2's cut, close to the
  // shifted cyan node. the two corrected colors stay close to each other
  auto seam = image_buffer::allocate ({ -1, 2, 2, 1 }, input.format ());
  for (int x : { -1, 0 })
    {
      seam (x, 2, 0) = .2f;
      seam (x, 2, 1) = .8f;
      seam (x, 2, 2) = x ? .67f : .70f;
      seam (x, 2, 3) = .5f;
    }
  s shifted{ .hue_shift = -20, .use_filter = false };
  shifted.curves[0][4] = 90;
  auto corrected = cases::apply (shifted, seam, target, budget).pixels;
  _check (std::abs (corrected (-1, 2, 0) - seam (-1, 2, 0)) > .05f);
  for (int c = 0; c < 4; ++c)
    _check (std::abs (corrected (-1, 2, c) - corrected (0, 2, c)) < .07f);

  const auto context = cases::context_of (input);
  for (int channel = 0; channel < 3; ++channel)
    for (bool weight : { false, true })
      {
        const typed_settings view (colorequal_view{ channel, weight });
        auto diagnostic = context;
        diagnostic.view = &view;
        s p;
        p.curves[channel].fill (channel == 0 ? 35.f : .1f);
        const auto mask = run_operation (input, present (bind_operation (p)),
                                         diagnostic, target, budget)
                              .pixels;
        _check (mask (-5, 3, 3) == .6f);
        bool green = false, red = false;
        for (int x = -5; x < 123; ++x)
          for (int y = 3; y < 131; ++y)
            {
              green |= mask (x, y, 0) == 0 && mask (x, y, 1) == 1
                       && mask (x, y, 2) == 0;
              red |= mask (x, y, 0) > mask (x, y, 1);
            }
        _check (red && (green == (weight && channel != 0)));
      }

  auto result = run_device (
      target, budget, {},
      [&] (device_chain &chain)
        {
          const auto left = colorequal_cursor (
              chain, seam, shifted, cases::context_of (seam), -1, 2);
          const auto right = colorequal_cursor (
              chain, seam, shifted, cases::context_of (seam), 0, 2);
          _check (left.hue > 3 && right.hue < -3);
          const auto hue
              = colorequal_cursor (chain, input, s{}, context, -5, 3);
          _check (hue.saturation > 0 && hue.brightness > 0
                  && std::isfinite (hue.hue));
          const auto picked
              = colorequal_hues (chain, input, context, { -5, 3, 1, 1 });
          _check (picked && picked->mean == picked->minimum
                  && picked->mean == picked->maximum);
          const auto area
              = colorequal_hues (chain, input, context, { -5, 3, 50, 7 });
          _check (area && area->minimum != area->maximum);
          const auto first = apply_operation (
              chain, input, present (bind_operation (s{})), context);
          const auto second = present (bind_operation (
              preset (s::name, operation (s::name).presets[2])));
          return apply_operation (chain, first, second, context);
        });
  _check (result.stats.target == target);
  const auto first = cases::apply (s{}, input, target, budget).pixels;
  const auto second
      = cases::apply (preset (s::name, operation (s::name).presets[2]), first,
                      target, budget)
            .pixels;
  for (int x = -5; x < 123; ++x)
    for (int c = 0; c < 4; ++c)
      _check (result.pixels (x, 3, c) == second (x, 3, c));
}
