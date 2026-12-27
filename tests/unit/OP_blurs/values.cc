/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "ir/edit_codec.h"
#include "ops/blurs/settings.h"
#include "tests/unit/UPGRADE/sample.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <array>
#include <numbers>

using namespace dt;
using enum ops::blur_type;

struct samples
{
  double center, right, down, corner;
};

static samples
_gaussian (int radius)
{
  // the impulse response of the order-zero Deriche filter is proportional
  // to (1 + a |x|) exp(-a |x|). the corner repeats over a whole quadrant
  const double a = 1.695 * 2 * std::numbers::sqrt2 / (radius - 1);
  const double q = std::exp (-a);
  const double h = 1 / (1 + 2 * (q / (1 - q) + a * q / ((1 - q) * (1 - q))));
  const double side = h * h * (1 + 2 * a) * q * q;
  return { h * h, side, side, (1 + h) * (1 + h) / 4 };
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto &spec = operation ("blurs");
  if (spec.version () != 2 || defaults ("blurs") != blurs_settings{}
      || !spec.presets.empty () || valid_operation (blurs_settings{ 3 })
      || valid_operation (blurs_settings{ 257 })
      || !valid_operation (blurs_settings{ 256 })
      || valid_operation (blurs_settings{ .blades = 2 })
      || valid_operation (blurs_settings{ .angle = 3.15f }))
    return 1;
  edit previous{};
  previous.stack
      = { { instance_id{ 1 }, blurs_settings{ .legacy_radius = 1 } },
          { instance_id{ 2 }, blurs_settings{ .legacy_radius = 12 } } };
  const auto upgraded = decode_edit (
      cases::read_bytes (std::filesystem::path (DT_FIXTURES) / "v1.edit"));
  if (*upgraded != previous
      || *decode_edit (encode_edit (upgraded)) != previous)
    return 2;

  const auto preset = decode_settings (
      cases::read_bytes (std::filesystem::path (DT_FIXTURES) / "v1.preset"));
  auto with_default = previous;
  with_default.stack[0].params = blurs_settings{};
  for (const auto &image : { previous, with_default })
    {
      const auto applied = apply_preset (image, instance_id{ 1 }, preset);
      if (!applied || (*applied)->stack[0].params != previous.stack[1].params)
        return 9;
    }
  constexpr float angle = std::numbers::pi_v<float> / 6;
  // positive rotation puts the downward vertex to the left, positive
  // direction descends from left to right in screen coordinates
  const auto lens_view = ops::blur_shape ({ .rotation = angle }, 103, true);
  const auto motion_view
      = ops::blur_shape ({ .type = motion, .angle = -angle }, 103, true);
  if (lens_view[92 * 103 + 27] <= 0 || lens_view[92 * 103 + 75] != 0
      || motion_view[67 * 103 + 80] <= 0 || motion_view[33 * 103 + 80] != 0)
    return 8;
  struct trial
  {
    blurs_settings p;
    samples full, half;
  };
  // independent samples from 568e41788a src/iop/blurs.c:379-416 with a unit
  // impulse and a repeated corner, before the 1e-6 sparse cutoff
  const std::array trials{
    trial{ {},
           { .009803922, .009803922, .009803922, .310048997 },
           { .054227941, .03125, .026654411, .369944841 } },
    trial{ { .type = motion },
           { .016806724, .016806724, .016806724, .500262618 },
           { .036363635, .03409091, .036363635, .536931872 } },
    trial{ { .blades = 3,
             .concavity = 1.25f,
             .linearity = .9f,
             .rotation = angle },
           { .015625, .01550293, .015075684, .307617188 },
           { .069531247, .02890625, .030859375, .360156238 } },
    trial{ { .type = motion,
             .angle = -angle,
             .curvature = 1.25f,
             .offset = -.25f },
           { .02055583, .009866798, .009866798, .592830241 },
           { .038422987, .021383228, .029736051, .674239934 } },
    trial{ { .type = gaussian }, _gaussian (8), _gaussian (4) },
    trial{ { .legacy_radius = 8 }, { .25, 0, 0, .5625 }, { .25, 0, 0, .5625 } }
  };
  const memory_budget budget (8 << 20);
  constexpr pixel_rect bounds{ -20, -20, 41, 41 };
  for (const auto &[p, full, half] : trials)
    {
      edit saved{};
      saved.stack = { { instance_id{ 1 }, p } };
      if (*decode_edit (encode_edit (cases::valid (saved))) != saved)
        return 3;
      for (double scale : { 1., .5 })
        {
          auto input = image_buffer::allocate (
              bounds, { color_model::rgb, channel_role::alpha }, { scale });
          for (int y = -20; y <= 20; ++y)
            for (int x = -20; x <= 20; ++x)
              {
                input (x, y, 0) = x == 0 && y == 0;
                input (x, y, 1) = x == -20 && y == -20;
                input (x, y, 2) = -2;
                input (x, y, 3) = (20 + x) / 64.f;
              }
          const auto result = cases::apply (p, input, device, budget);
          const auto &out = result.pixels;
          const auto expected = scale == 1 ? full : half;
          const auto near
              = [] (double a, double b) { return std::abs (a - b) <= 4e-6; };
          if (result.stats.target != device || out.bounds () != bounds
              || out.grid () != input.grid ()
              || !near (out (0, 0), expected.center)
              || !near (out (2, 0), expected.right)
              || !near (out (0, 2), expected.down)
              || !near (out (-20, -20, 1), expected.corner))
            return 4;
          const int reach = p.type == gaussian ? 20 : int (8 * scale);
          if (cases::reach (p, 41, 41, scale) != reach)
            return 5;
          for (int y = -20; y <= 20; ++y)
            for (int x = -20; x <= 20; ++x)
              if (out (x, y, 3) != input (x, y, 3) || !near (out (x, y, 2), -2)
                  || ((std::abs (x) > reach || std::abs (y) > reach)
                      && out (x, y) != 0))
                return 6;
        }
    }
  if (cases::reach (blurs_settings{}, 41, 41, .05) != 2
      || cases::reach (blurs_settings{}, 41, 41, 2) != 8)
    return 7;
}
