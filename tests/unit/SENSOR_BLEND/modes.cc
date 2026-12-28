/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/coverage.h"
#include "runtime/device.h"

#include <cmath>
#include <cstdio>

using namespace dt;

namespace
{
// 568e41788a src/develop/blends/blendif_raw.c:71-325. the two operands are
// 1/4 and 3/4, on opposite sides of the contrast pivot
struct sample
{
  dt_develop_blend_mode_t mode;
  float forward, reverse;
  bool square = false;
};

constexpr sample modes[]{ { DEVELOP_BLEND_NORMAL2, .75f, .25f },
                          { DEVELOP_BLEND_AVERAGE, .5f, .5f },
                          { DEVELOP_BLEND_DIFFERENCE2, .5f, .5f },
                          { DEVELOP_BLEND_BOUNDED, .75f, .25f },
                          { DEVELOP_BLEND_LIGHTEN, .75f, .75f },
                          { DEVELOP_BLEND_ADD, 1, 1 },
                          { DEVELOP_BLEND_SCREEN, .8125f, .8125f },
                          { DEVELOP_BLEND_DARKEN, .25f, .25f },
                          { DEVELOP_BLEND_SUBTRACT, 0, 0 },
                          { DEVELOP_BLEND_MULTIPLY, .1875f, .1875f },
                          { DEVELOP_BLEND_OVERLAY, .375f, .625f, true },
                          { DEVELOP_BLEND_SOFTLIGHT, .4375f, .5625f, true },
                          { DEVELOP_BLEND_HARDLIGHT, .625f, .375f, true },
                          { DEVELOP_BLEND_VIVIDLIGHT, .5f, .5f, true },
                          { DEVELOP_BLEND_LINEARLIGHT, .75f, .25f, true },
                          { DEVELOP_BLEND_PINLIGHT, .5f, .5f, true } };
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const pixel_rect area{ 5, 3, 37, 17 };
  const sample_grid grid{ .5, .25, .125 };
  const sample_format sensor{ color_model::none, channel_role::sensor };
  auto a = image_buffer::allocate (area, sensor, grid);
  auto b = image_buffer::allocate (area, sensor, grid);
  for (int y = 3; y < 20; ++y)
    for (int x = 5; x < 42; ++x)
      {
        a (x, y) = .25f;
        b (x, y) = .75f;
      }
  a (5, 3) = -.25f;
  b (5, 3) = 2;
  constexpr mask_id id{ 8 };
  instance item{ { 1 }, {}, true, id };
  for (const auto &sample : modes)
    for (const bool reverse : { false, true })
      for (const float opacity : { 0.f, .5f, 1.f })
        {
          item.mode = sample.mode;
          if (reverse)
            item.mode
                = dt_develop_blend_mode_t (item.mode | DEVELOP_BLEND_REVERSE);
          item.opacity = opacity;
          const auto result = run_device (
              target, memory_budget (SIZE_MAX), {},
              [&] (device_chain &chain)
                {
                  const mask spot{ item.id,
                                   ellipse{ { .5f, .5f }, .25f, .25f } };
                  const coverage_planes planes{
                    { id, make_coverage (chain, spot, a, &b, {}) }
                  };
                  return blend_scene (chain, a, b, item, planes);
                });
          const auto &pixels = result.pixels;
          if (result.stats.target != target || result.stats.retry_code
              || pixels.grid () != grid || pixels.bounds () != area
              || pixels.format () != sensor)
            return 1;
          const float start = reverse ? .75f : .25f;
          const float mix = sample.square ? opacity * opacity : opacity;
          const float center = std::lerp (
              start, reverse ? sample.reverse : sample.forward, mix);
          const float edge = sample.mode == DEVELOP_BLEND_NORMAL2
                                 ? (reverse ? 2.f : -.25f)
                                 : float (reverse);
          if (pixels (23, 11) != center || pixels (41, 19) != start
              || pixels (5, 3) != edge)
            {
              std::fprintf (stderr,
                            "mode %u, opacity %f, center %f, edge %f\n",
                            unsigned (item.mode), opacity, pixels (23, 11),
                            pixels (5, 3));
              return 2;
            }
        }
}
