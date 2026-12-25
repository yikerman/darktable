/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "runtime/operation.h"
#include "tests/unit/support/operations.h"

#include <cmath>

using namespace dt;

int
main ()
{
  const pixel_rect bounds{ 0, 0, 3, 1 };
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  constexpr float source[][4]
      = { { .3f, .4f, .5f, .25f }, { 0, .4f, .8f, .5f }, { -.1f, 2, 1, 1 } };
  for (int x = 0; x < 3; ++x)
    for (int c = 0; c < 4; ++c)
      input (x, 0, c) = source[x][c];
  edit image{};
  image.stack = { { instance_id{ 8 }, defaults ("velvia") } };
  auto &params = std::get<operation_values> (image.stack.front ().params);
  const auto apply = [&]
    {
      return run_operation (input, cases::context_of (params, input),
                            backend::cpu, memory_budget (1024))
          .pixels;
    };
  for (float bias : { 0.f, 1.f })
    {
      params.fields.at ("bias") = bias;
      const auto out = apply ();
      // both swatches have lightness .4. the fully saturated one loses
      // the entire boost at maximum bias.
      const float delta = bias ? .02343768f : .03421884f;
      if (!(std::abs (out (0, 0, 0) - (.3f - delta)) < 1e-6f)
          || !(std::abs (out (0, 0, 2) - (.5f + delta)) < 1e-6f)
          || !(std::abs (out (1, 0, 2) - (bias ? .8f : .8525014f)) < 1e-6f)
          || out (0, 0, 3) != .25f || out (1, 0, 3) != .5f)
        return 1;
      if (decode_edit (encode_edit (image)) != image)
        return 2;
    }
  params.fields.at ("strength") = 0.f;
  auto plain = apply ();
  for (int x = 0; x < 3; ++x)
    for (int c = 0; c < 4; ++c)
      if (plain (x, 0, c) != source[x][c])
        return 3;
}
