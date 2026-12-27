/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorbalance/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <array>
#include <cmath>
#include <iostream>
#include <limits>

using namespace dt;
using ops::colorbalance_mode;
using ops::colorbalance_settings;

namespace
{
using lab = std::array<float, 3>;
constexpr std::array input_samples{ lab{ 50, 0, 0 },   lab{ 25, 20, 0 },
                                    lab{ 75, 20, 0 },  lab{ 50, 40, 0 },
                                    lab{ 50, 0, 20 },  lab{ 50, 0, -20 },
                                    lab{ 50, -20, 0 }, lab{ -7, 0, 0 },
                                    lab{ 130, 0, 0 } };

// double-precision grading equations and the pinned matrices on the Lab
// stripes from retirement-reference/test.py and two out-of-range neutrals
constexpr std::array sop{
  lab{ 49.9999893f, 9.2818759f, 2.0858434f },
  lab{ 25.2168874f, 24.4013368f, 1.7674054f },
  lab{ 75.2047743f, 31.4276971f, 3.3209037f },
  lab{ 50.4446836f, 46.5513651f, 3.0532402f },
  lab{ 50.0132127f, 9.4033465f, 20.5174818f },
  lab{ 49.9811868f, 9.1089065f, -16.7074799f },
  lab{ 49.8177561f, -9.3048225f, 1.6903921f },
  lab{ 0.0000000f, 0.0000000f, 0.0000000f },
  lab{ 129.9999847f, 20.5326358f, 4.6141387f },
};
constexpr std::array lgg{
  lab{ 50.1342537f, 20.3319130f, 4.8654959f },
  lab{ 25.5736650f, 30.9570519f, 4.1020251f },
  lab{ 75.6497596f, 46.4154036f, 7.7296535f },
  lab{ 51.1376517f, 56.9304028f, 7.0769021f },
  lab{ 50.1643349f, 20.5792995f, 23.2757743f },
  lab{ 50.0914548f, 19.9789212f, -13.8081401f },
  lab{ 49.7181280f, 1.8752456f, 3.9538291f },
  lab{ 0.0000000f, 0.0000000f, 0.0000000f },
  lab{ 130.2969939f, 44.9766587f, 10.7630673f },
};
constexpr std::array srgb{
  lab{ 51.6838066f, 7.1337442f, 2.6775290f },
  lab{ 27.0994007f, 25.4695921f, 3.3317643f },
  lab{ 78.5926944f, 32.2435291f, 5.7068150f },
  lab{ 54.1564901f, 49.4944795f, 6.5903316f },
  lab{ 51.9912496f, 8.3648445f, 23.0395654f },
  lab{ 51.2450212f, 5.3405362f, -17.9734104f },
  lab{ 50.6547346f, -16.2824571f, 1.0423811f },
  lab{ 0.0000000f, 0.0000000f, 0.0000000f },
  lab{ 134.0195786f, 16.9666650f, 6.3907840f },
};
constexpr std::array graded{
  lab{ 41.4800266f, -5.3904698f, 13.9079170f },
  lab{ 2.4128915f, -1.6248296f, 4.1601578f },
  lab{ 76.6414148f, 18.9722712f, 13.0468699f },
  lab{ 41.9780355f, 38.3245683f, 14.8438513f },
  lab{ 41.4828545f, -4.9789468f, 37.0563801f },
  lab{ 41.4775581f, -5.6672117f, -8.9879545f },
  lab{ 41.5290986f, -27.5434560f, 13.9803222f },
  lab{ 0.0000000f, 0.0000000f, 0.0000000f },
  lab{ 159.2427225f, -11.4736347f, 15.8683502f },
};
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto &spec = operation ("colorbalance");
  const auto base = defaults ("colorbalance");
  if (base != operation_values (colorbalance_settings{}) || spec.order != 41
      || spec.presets.size () != 6
      || std::string_view (spec.aliases) != colorbalance_settings::aliases)
    return 1;

  constexpr pixel_rect extent{ -7, 19, int (input_samples.size ()), 1 };
  auto input = image_buffer::allocate (
      extent, { color_model::lab, channel_role::alpha });
  for (std::size_t i = 0; i < input_samples.size (); ++i)
    {
      for (int c = 0; c < 3; ++c)
        input (extent.x + int (i), extent.y, c) = input_samples[i][c];
      input (extent.x + int (i), extent.y, 3) = float (i) / 8.f;
    }

  const auto matches
      = [&] (const operation_values &values, const auto &expected)
    {
      const auto result
          = cases::apply (values, input, target, memory_budget{ 64 * 1024 });
      if (result.stats.target != target || result.pixels.bounds () != extent
          || result.pixels.format () != input.format ()
          || result.pixels.grid () != input.grid ())
        return false;
      for (std::size_t i = 0; i < expected.size (); ++i)
        {
          for (int c = 0; c < 3; ++c)
            {
              const float actual
                  = result.pixels (extent.x + int (i), extent.y, c);
              // different CIELAB cube-root and power approximations
              if (!(std::abs (actual - expected[i][c]) < .005f))
                {
                  std::cerr << "patch " << i << ", channel " << c << ": "
                            << actual << " expected " << expected[i][c]
                            << '\n';
                  return false;
                }
            }
          if (result.pixels (extent.x + int (i), extent.y, 3)
              != float (i) / 8.f)
            return false;
        }
      return true;
    };
  auto neutral = input_samples;
  neutral[7] = {};
  if (!matches (base, neutral))
    return 2;

  colorbalance_settings p{ .gain = { 1, 1.15f, 1, 1 },
                           .saturation = .75f,
                           .saturation_out = 1.25f };
  if (!matches (p, sop))
    return 3;
  p.mode = colorbalance_mode::lift_gamma_gain;
  if (!matches (p, lgg))
    return 4;
  p.mode = colorbalance_mode::srgb;
  p.grey = 50.f;
  p.contrast = .75f;
  if (!matches (p, srgb))
    return 5;

  const colorbalance_settings complex{ .lift = { .96f, 1, 1.025f, 1 },
                                       .gamma = { .9f, 1.05f, 1, 1 },
                                       .gain = { 1.1f, 1, 1, .9f },
                                       .saturation = .65f,
                                       .saturation_out = 1.15f,
                                       .grey = 25.f,
                                       .contrast = .85f };
  if (!matches (complex, graded))
    return 6;

  auto white = input_samples;
  // a zero CDL power maps even a black base to ProPhoto (1, 1, 1)
  white.fill ({ 100, float (500 * (std::cbrt (.96422 / .9642) - 1)),
                float (200 * (1 - std::cbrt (.82521 / .8249))) });
  const colorbalance_settings zero_power{ .gamma = { 2, 1, 1, 1 },
                                          .gain = { 0, 1, 1, 1 } };
  if (!matches (zero_power, white))
    return 7;

  for (const auto mode :
       { colorbalance_mode::lift_gamma_gain,
         colorbalance_mode::slope_offset_power, colorbalance_mode::srgb })
    {
      const colorbalance_settings extreme{ .mode = mode,
                                           .gamma = { .001f, 1, 1, 1 },
                                           .gain = { 1, 0, 1, 1 },
                                           .saturation_out = 2,
                                           .grey = .1f,
                                           .contrast = .01f };
      const auto result
          = cases::apply (extreme, input, target, memory_budget{ 64 * 1024 });
      if (result.stats.target != target
          || result.pixels (extent.x + extent.width - 1, extent.y, 0) < 1e6f)
        return 8;
      for (int x = extent.x; x < extent.x + extent.width; ++x)
        for (int c = 0; c < 3; ++c)
          if (!std::isfinite (result.pixels (x, extent.y, c)))
            return 9;
    }

  edit photo{};
  photo.stack = { { instance_id{ 8 }, complex } };
  if (*decode_edit (encode_edit (cases::valid (photo))) != photo)
    return 10;

  auto invalid = base;
  invalid.fields.at ("mode") = std::int32_t (3);
  if (valid_operation (invalid))
    return 11;
  for (const auto *field :
       { "contrast", "grey", "gamma_factor", "saturation_out", "gain_red" })
    for (const auto value :
         { -.01f, 1000.f, std::numeric_limits<float>::infinity (),
           std::numeric_limits<float>::quiet_NaN () })
      {
        invalid = base;
        invalid.fields.at (field) = value;
        if (valid_operation (invalid))
          return 12;
      }
}
