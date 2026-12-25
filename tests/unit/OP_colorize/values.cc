/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "runtime/operation.h"
#include "runtime/tiles.h"
#include "tests/unit/support/operations.h"

#include <cmath>

using namespace dt;

int
main ()
{
  constexpr pixel_rect bounds{ -2, 7, 5, 1 };
  constexpr float levels[]{ 0, 50, 100, -20, 134 };
  auto lab = image_buffer::allocate (
      bounds, { color_model::lab, channel_role::alpha });
  for (int x = 0; x < 5; ++x)
    {
      lab (x - 2, 7, 0) = levels[x];
      lab (x - 2, 7, 1) = -3;
      lab (x - 2, 7, 2) = 29;
      lab (x - 2, 7, 3) = x * .25f;
    }

  edit image{};
  image.stack.push_back ({ instance_id{ 5 }, defaults ("colorize") });
  auto &p = std::get<operation_values> (image.stack.front ().params);
  auto apply = [&]
    {
      return run_operation (lab, cases::context_of (p, lab), backend::cpu,
                            memory_budget{ 4096 })
          .pixels;
    };

  // LittleCMS linear Rec.709 -> D50 Lab reference tints for cyan, gray and RGB
  // (.6, .5, .2)
  p.fields.at ("hue") = .5f;
  p.fields.at ("saturation") = 1.f;
  for (float mix : { 0.f, 25.f, 100.f })
    {
      p.fields.at ("source_mix") = mix;
      const auto out = apply ();
      for (int x = 0; x < 5; ++x)
        {
          const float expected
              = 90.6665325f + (levels[x] - 50.f) * mix / 100.f;
          if (!(std::abs (out (x - 2, 7, 0) - expected) < .0002f)
              || !(std::abs (out (x - 2, 7, 1) + 50.6624687f) < .0002f)
              || !(std::abs (out (x - 2, 7, 2) + 14.9606180f) < .0002f)
              || out (x - 2, 7, 3) != x * .25f)
            return 1;
        }
      if (decode_edit (encode_edit (image)) != image)
        return 2;
    }
  p.fields.at ("saturation") = 0.f;
  const auto gray = apply ();
  if (!(std::abs (gray (-1, 7, 0) - 76.0692596f) < .0002f)
      || !(std::abs (gray (-1, 7, 1)) < .0002f)
      || !(std::abs (gray (-1, 7, 2)) < .0002f))
    return 3;

  p.fields.at ("hue") = .125f;
  p.fields.at ("saturation") = .5f;
  p.fields.at ("lightness") = 40.f;
  p.fields.at ("source_mix") = 0.f;
  const auto tint = apply ();
  if (!(std::abs (tint (1, 7, 0) - 76.3181865f) < .0002f)
      || !(std::abs (tint (1, 7, 1) + .8832170f) < .0002f)
      || !(std::abs (tint (1, 7, 2) - 34.5260037f) < .0002f))
    return 4;

  pinned_source source (std::array<std::uint8_t, 1>{ 4 });
  image.source = source.id ();
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto request = capture_request (std::make_shared<const edit> (image),
                                        resources, { bounds });
  auto input = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int x = -2; x < 3; ++x)
    for (int c = 0; c < 4; ++c)
      input (x, 7, c) = c == 3 ? .25f : .125f * x;
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.working = image.working;
  facts.full = facts.active = bounds;
  const auto tiled = evaluate_tiled (request, { source.id (), facts, input },
                                     memory_budget{ 4096 }, { 2, 1 });
  constexpr float expected[]{ .6f, .5f, .2f, .25f };
  for (int x = -2; x < 3; ++x)
    for (int c = 0; c < 4; ++c)
      if (!(std::abs (tiled.pixels (x, 7, c) - expected[c]) < .000005f))
        return 5;
  p.fields.at ("hue") = 180.f;
  if (valid_operation (p))
    return 6;
}
