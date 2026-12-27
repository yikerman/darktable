/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorcorrection/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

using namespace dt;

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  using sample = std::array<float, 4>;
  constexpr std::array samples{
    sample{ 25, 20, 0, .25f },    sample{ 75, 20, 0, .5f },
    sample{ 50, 0, 0, 1 },        sample{ 0, -20, 9, 0 },
    sample{ 100, -20, -9, .75f }, sample{ -25, 20, 0, .4f },
    sample{ 125, 20, 0, .8f }
  };
  constexpr std::array signed_output{
    sample{ 25, -15, -3.5f, .25f }, sample{ 75, -25, 3.5f, .5f },
    sample{ 50, 0, 0, 1 },          sample{ 0, 30, -16, 0 },
    sample{ 100, 10, 16, .75f },    sample{ -25, -5, -10.5f, .4f },
    sample{ 125, -35, 10.5f, .8f }
  };
  constexpr pixel_rect bounds{ -7, 3, int (samples.size ()), 1 };
  auto input = image_buffer::allocate (
      bounds, { color_model::lab, channel_role::alpha }, { .5, -4, 7 });
  for (std::size_t i = 0; i < samples.size (); ++i)
    for (int c = 0; c < 4; ++c)
      input (bounds.x + int (i), bounds.y, c) = samples[i][c];

  const auto matches
      = [&] (const operation_values &params, const auto &expected)
    {
      const auto result
          = cases::apply (params, input, target, memory_budget{ 4096 });
      if (result.stats.target != target)
        throw std::runtime_error ("unexpected backend fallback");
      if (result.pixels.bounds () != bounds
          || result.pixels.format () != input.format ()
          || result.pixels.grid () != input.grid ())
        return false;
      for (std::size_t i = 0; i < expected.size (); ++i)
        for (int c = 0; c < 4; ++c)
          {
            const float diff
                = std::abs (result.pixels (bounds.x + int (i), bounds.y, c)
                            - expected[i][c]);
            if (!(diff <= (c == 0 || c == 3 ? 0.f : 3e-6f)))
              return false;
          }
      return true;
    };

  using settings = ops::colorcorrection_settings;
  const auto initial = defaults ("colorcorrection");
  if (initial != operation_values (settings{}) || !matches (initial, samples))
    return 1;

  constexpr settings adjusted{
    .hia = 10, .hib = -7, .loa = -10, .lob = 7, .saturation = -1
  };
  if (!matches (adjusted, signed_output))
    return 2;
  auto gray = samples;
  for (auto &pixel : gray)
    pixel[1] = pixel[2] = 0;
  auto desaturated = adjusted;
  desaturated.saturation = 0;
  if (!matches (desaturated, gray))
    return 3;

  edit image{};
  image.stack = { { instance_id{ 8 }, adjusted } };
  if (*decode_edit (encode_edit (cases::valid (image))) != image)
    return 4;

  const auto &choices = operation ("colorcorrection").presets;
  constexpr std::array names{ "warm tone", "warming filter",
                              "cooling filter" };
  constexpr std::array expected_presets{
    settings{ .hib = 3 }, settings{ .hia = -.95f, .hib = 4.5f, .loa = 3.55f },
    settings{ .hia = .95f, .hib = -4.5f, .loa = -3.55f }
  };
  if (choices.size () != names.size ())
    return 5;
  for (std::size_t i = 0; i < names.size (); ++i)
    if (choices[i].label != std::string_view (names[i])
        || preset ("colorcorrection", choices[i])
               != operation_values (expected_presets[i]))
      return 6;

  constexpr auto invalid = std::numeric_limits<float>::quiet_NaN ();
  for (const auto p :
       { settings{ .hia = 40.01f }, settings{ .hib = -40.01f },
         settings{ .loa = invalid }, settings{ .lob = 40.01f },
         settings{ .saturation = -3.01f }, settings{ .saturation = 3.01f } })
    if (valid_operation (p))
      return 7;
}
