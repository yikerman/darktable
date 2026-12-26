/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/sigmoid/settings.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <string_view>

using namespace dt;

// more light never gives a darker gray, from none to far above the white
int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  constexpr int count = 160;
  auto input = image_buffer::allocate (
      { 0, 0, count, 1 }, { color_model::rgb, channel_role::alpha });
  for (int x = 0; x < count; ++x)
    for (int c = 0; c < 4; ++c)
      input (x, 0, c) = c == 3 ? 1
                        : x    ? float (std::pow (10., x / 4. - 36))
                               : 0;
  const auto target
      = bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  for (const float contrast : { .1f, 1.5f, 10.f })
    for (const float skew : { -1.f, 0.f, 1.f })
      for (const float white : { .2f, 1.f, 16.f })
        for (const float black : { 0.f, .000152f })
          {
            auto context = cases::context_of (input);
            context.delivery = &target;
            const sigmoid_settings p{ contrast, skew, white, black };
            const auto out
                = run_operation (input, present (bind_operation (p)), context,
                                 device, memory_budget (SIZE_MAX))
                      .pixels;
            if (!(out (0, 0, 0) <= black + 1e-6f))
              return 1;
            for (int x = 1; x < count; ++x)
              if (!(out (x, 0, 0) >= out (x - 1, 0, 0) - 1e-5f * white))
                return 2;
          }
}
