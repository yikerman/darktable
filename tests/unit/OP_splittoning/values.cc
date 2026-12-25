/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "runtime/operation.h"
#include "tests/unit/support/operations.h"

#include <stdexcept>

using namespace dt;

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  constexpr pixel_rect bounds{ -4, 7, 9, 1 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int x = -4; x <= 4; ++x)
    {
      for (int c = 0; c < 3; ++c)
        input (x, 7, c) = (x + 4) / 8.f;
      input (x, 7, 3) = (x + 5) / 10.f;
    }
  edit image{};
  image.stack = { { instance_id{ 8 }, defaults ("splittoning") } };
  auto &p = std::get<operation_values> (image.stack.front ().params);
  const auto apply = [&]
    {
      auto result = run_operation (input, cases::context_of (p, input), target,
                                   memory_budget{ 4096 });
      if (result.stats.target != target)
        throw std::runtime_error ("unexpected backend fallback");
      return result.pixels;
    };
  // red and cyan at full saturation, with a neutral band from .375 through
  // .625
  p.fields.at ("shadow_saturation") = 1.f;
  p.fields.at ("highlight_hue") = .5f;
  p.fields.at ("highlight_saturation") = 1.f;
  p.fields.at ("compress") = 27.5f;
  const auto ramp = apply ();
  constexpr float red[]{ 0,     .1875f, .3125f, .375f, .5f,
                         .625f, .6875f, .8125f, 1 };
  constexpr float cyan[]{ 0,     .0625f, .1875f, .375f, .5f,
                          .625f, .8125f, .9375f, 1 };
  for (int x = -4; x <= 4; ++x)
    {
      if (ramp (x, 7, 0) != red[x + 4] || ramp (x, 7, 1) != cyan[x + 4]
          || ramp (x, 7, 2) != cyan[x + 4])
        return 1;
      if (ramp (x, 7, 3) != input (x, 7, 3))
        return 2;
    }
  if (decode_edit (encode_edit (image)) != image)
    return 3;

  // HSL lightness of this out-of-gamut sample is .5. the midtone band bypasses
  // clipping.
  input (0, 7, 0) = -.25f;
  input (0, 7, 1) = 1.25f;
  input (0, 7, 2) = .9f;
  p.fields.at ("compress") = 100.f;
  const auto mid = apply ();
  for (int c = 0; c < 4; ++c)
    if (mid (0, 7, c) != input (0, 7, c))
      return 4;

  p.fields.at ("compress") = 0.f;
  for (float balance : { 0.f, 100.f })
    {
      p.fields.at ("balance") = balance;
      const auto extreme = apply ();
      if (extreme (0, 7, 0) != (balance ? 0 : 1)
          || extreme (0, 7, 1) != (balance ? 1 : 0)
          || extreme (0, 7, 2) != (balance ? 1 : 0)
          || extreme (0, 7, 3) != input (0, 7, 3))
        return 5;
    }
  p.fields.at ("balance") = 101.f;
  if (valid_operation (p))
    return 6;

  const auto &presets = operation ("splittoning").presets;
  if (presets.size () != 4)
    return 7;
  for (const auto &choice : presets)
    {
      p = preset ("splittoning", choice);
      if (!valid_operation (p) || decode_edit (encode_edit (image)) != image)
        return 8;
      if (apply () (0, 7, 3) != input (0, 7, 3))
        return 9;
    }
}
