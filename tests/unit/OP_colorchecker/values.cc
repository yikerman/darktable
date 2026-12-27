/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorchecker/settings.h"
#include "runtime/operation.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;

static void
_near (float v, float expected, float eps = .002f,
       std::source_location site = std::source_location::current ())
{
  if (!(std::abs (v - expected) <= eps))
    {
      std::fprintf (stderr, "line %u: got %.8g expected %.8g\n", site.line (),
                    v, expected);
      std::abort ();
    }
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget pool (4 << 20);
  const pixel_rect bounds{ -7, 2, 7, 1 };
  auto input = image_buffer::allocate (
      bounds, { color_model::lab, channel_role::alpha });
  constexpr chart::lab probes[]{ { 50, 0, 0 },     { 51, 0, 0 },
                                 { 90, 0, 0 },     { 60, 10, 10 },
                                 { 60, -10, -10 }, { 40, 10, -10 },
                                 { 40, -10, 10 } };
  for (int i = 0; i < 7; ++i)
    {
      for (int c = 0; c < 3; ++c)
        input (i - 7, 2, c) = probes[i][c];
      input (i - 7, 2, 3) = (i + 1) / 8.f;
    }
  auto p = defaults ("colorchecker");
  const auto render = [&] (const image_buffer &in)
    {
      auto result = cases::apply (p, in, target, pool);
      if (result.stats.target != target || result.pixels.grid () != in.grid ())
        std::abort ();
      return result.pixels;
    };
  const auto identity = render (input);
  if (p.as<ops::colorchecker_settings> ().patches.size () != 24
      || operation (p.name).presets.size () != 8)
    return 1;
  for (int x = -7; x < 0; ++x)
    for (int c = 0; c < 4; ++c)
      if (identity (x, 2, c) != input (x, 2, c))
        return 2;

  // the four outer anchors are a regular tetrahedron, each radial weight
  // is -1/4 of the center weight. solve the two remaining scalar equations
  std::vector<chart::patch> patches;
  for (auto probe : { 0, 3, 4, 5, 6 })
    patches.push_back ({ "", probes[probe], probes[probe] });
  patches[0].reference[1] = 6;
  p.fields.at ("patches") = ops::checker_values (patches);
  auto out = render (input);
  const float expected[]{ 6, 5.9248555354f, -4.2209077052f, 10, -10, 10, -10 };
  for (int i = 0; i < 7; ++i)
    {
      _near (out (i - 7, 2, 0), probes[i][0]);
      _near (out (i - 7, 2, 1), expected[i]);
      _near (out (i - 7, 2, 2), probes[i][2]);
      if (out (i - 7, 2, 3) != input (i - 7, 2, 3))
        return 3;
    }
  const auto small = render (input.crop ({ -6, 2, 2, 1 }));
  _near (small (-6, 2, 1), expected[1]);
  _near (small (-5, 2, 1), expected[2]);
  // use the same tetrahedron solve at L = 100000, with the outer pairs
  // at squared distances 99940^2 + 200 and 99960^2 + 200
  input (-7, 2, 0) = 100000.f;
  _near (render (input) (-7, 2, 1), -52.076576f);
  const pinned_source original (std::array<std::uint8_t, 1>{ 1 });
  edit image{};
  image.source = original.id ();
  image.stack = { { instance_id{ 8 }, p, true, mask_id{ 1 } } };
  image.masks.emplace (mask_id{ 1 }, mask{ instance_id{ 8 }, .4f });
  if (*decode_edit (encode_edit (cases::valid (image))) != image)
    return 4;

  revision_resources resources;
  resources.originals.emplace (original.id (), original);
  auto request = capture_request (cases::valid (image), resources, { bounds });
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int i = -7; i < 0; ++i)
    for (int c = 0; c < 4; ++c)
      rgb (i, 2, c) = c == 3 ? .125f : .184f;
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = image.working;
  const decoded_image source{ image.source, facts, rgb };
  const auto whole = evaluate_photo (request, source);
  tile_stats stats;
  const auto part = evaluate_tiled (request, source, pool,
                                    { 3, 1, false, &stats, target });
  if (stats.tiles != 3 || stats.max_input_pixels != 3
      || (target != backend::cpu && stats.device_tiles != 3))
    return 5;
  if (!(part.pixels (-7, 2, 0) > .19f) || part.pixels (-7, 2, 3) != .125f)
    return 6;
  for (int i = -7; i < 0; ++i)
    for (int c = 0; c < 4; ++c)
      _near (part.pixels (i, 2, c), whole.pixels (i, 2, c), .00001f);

  for (auto &patch : patches)
    for (int c = 0; c < 3; ++c)
      {
        const float center = probes[0][c];
        const float offset = (patch.source[c] - center) / 160.f;
        patch.reference[c] += center + offset - patch.source[c];
        patch.source[c] = center + offset;
      }
  p.fields.at ("patches") = ops::checker_values (patches);
  input (-7, 2, 0) = 50.f;
  _near (render (input) (-7, 2, 1), 6.f);

  for (const auto &choice : operation (p.name).presets)
    {
      p = preset ("colorchecker", choice);
      auto list = p.as<ops::colorchecker_settings> ().patches;
      if (list.size () != 24 && list.size () != 49)
        return 7;
      for (int i = 0; i < 7; ++i)
        for (int c = 0; c < 3; ++c)
          input (i - 7, 2, c) = list[i].source[c];
      auto corrected = render (input);
      for (int i = 0; i < 7; ++i)
        for (int c = 0; c < 3; ++c)
          _near (corrected (i - 7, 2, c), list[i].reference[c], .004f);
      image.stack[0].params = p;
      if (*decode_edit (encode_edit (cases::valid (image))) != image)
        return 8;
    }
  p.fields.at ("patches") = std::vector<float>{};
  const auto empty = render (input);
  if (empty (-7, 2, 1) != input (-7, 2, 1))
    return 9;
  for (auto invalid : { std::vector<float>{ 1, 2 },
                        std::vector<float> (50 * 6), std::vector<float> (12) })
    {
      p.fields.at ("patches") = invalid;
      if (valid_operation (p))
        return 10;
    }
}
