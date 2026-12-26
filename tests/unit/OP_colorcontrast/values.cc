/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorcontrast/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <array>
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
  constexpr std::array input_samples{ sample{ 30, -20, 14, .25f },
                                      sample{ 70, 10, -18, .5f },
                                      sample{ 53, 0, 0, 1 },
                                      sample{ 125, 90, -300, 0 },
                                      sample{ -10, -100, 400, .75f } };
  constexpr std::array scaled{ sample{ 30, -30, 7, .25f },
                               sample{ 70, 15, -9, .5f },
                               sample{ 53, 0, 0, 1 },
                               sample{ 125, 135, -150, 0 },
                               sample{ -10, -150, 200, .75f } };
  constexpr std::array limits{ sample{ 30, 0, 70, .25f },
                               sample{ 70, 0, -90, .5f },
                               sample{ 53, 0, 0, 1 },
                               sample{ 125, 0, -1500, 0 },
                               sample{ -10, 0, 2000, .75f } };
  constexpr pixel_rect bounds{ -3, 7, int (input_samples.size ()), 1 };
  auto input = image_buffer::allocate (
      bounds, { color_model::lab, channel_role::alpha });
  for (std::size_t i = 0; i < input_samples.size (); ++i)
    for (int c = 0; c < 4; ++c)
      input (bounds.x + int (i), bounds.y, c) = input_samples[i][c];

  const auto matches
      = [&] (const operation_values &params, const auto &expected)
    {
      auto result
          = cases::apply (params, input, target, memory_budget{ 4096 });
      if (result.stats.target != target)
        throw std::runtime_error ("unexpected backend fallback");
      if (result.pixels.bounds () != bounds
          || result.pixels.format () != input.format ()
          || result.pixels.grid () != input.grid ())
        return false;
      for (std::size_t i = 0; i < expected.size (); ++i)
        for (int c = 0; c < 4; ++c)
          if (result.pixels (bounds.x + int (i), bounds.y, c)
              != expected[i][c])
            return false;
      return true;
    };

  const auto defaults_ = defaults ("colorcontrast");
  if (defaults_.as<ops::colorcontrast_settings> ().a_steepness != 1
      || defaults_.as<ops::colorcontrast_settings> ().b_steepness != 1
      || !matches (defaults_, input_samples))
    return 1;

  const operation_values params = ops::colorcontrast_settings{ 1.5f, .5f };
  if (!matches (params, scaled)
      || !matches (ops::colorcontrast_settings{ 0, 5 }, limits))
    return 2;

  edit image{};
  image.stack = { { instance_id{ 8 }, params } };
  if (*decode_edit (encode_edit (cases::valid (image))) != image)
    return 3;

  for (float invalid : { -.01f, 5.01f, std::numeric_limits<float>::infinity (),
                         std::numeric_limits<float>::quiet_NaN () })
    if (valid_operation (ops::colorcontrast_settings{ invalid, 1 })
        || valid_operation (ops::colorcontrast_settings{ 1, invalid }))
      return 4;
}
