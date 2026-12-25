/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "runtime/operation.h"
#include "runtime/support.h"
#include "runtime/tiles.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;

static void
_expect (float value, double expected, double tolerance = .002,
         std::source_location at = std::source_location::current ())
{
  if (!(std::abs (value - expected) <= tolerance))
    {
      std::fprintf (stderr, "line %u: got %.9g, expected %.9g\n", at.line (),
                    value, expected);
      std::abort ();
    }
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const sample_format lab{ color_model::lab, channel_role::alpha };
  const memory_budget budget (8 * 1024 * 1024);
  auto p = defaults ("lowpass");
  auto &algorithm = std::get<std::int32_t> (p.fields.at ("algorithm"));
  const auto run = [&] (const image_buffer &in, pixel_rect frame)
    {
      const auto result = run_operation (
          in, { p, frame, DT_COLORSPACE_LIN_REC709 }, device, budget);
      if (result.stats.target != device || result.stats.submitted != 2
          || result.pixels.grid () != in.grid ())
        throw std::runtime_error ("unexpected lowpass execution");
      return result.pixels;
    };
  const auto apply
      = [&] (const image_buffer &in) { return run (in, in.bounds ()); };
  constexpr pixel_rect step{ 7, -13, 31, 13 };
  constexpr operation_grid grid{ step.width, step.height, .5 };
  auto input = image_buffer::allocate (step, lab, { .5 });
  const auto fill = [&] (float left, float right)
    {
      for (int y = -13; y < 0; ++y)
        for (int x = 7; x < 38; ++x)
          {
            input (x, y) = x < 22 ? left : right;
            input (x, y, 1) = 160;
            input (x, y, 2) = -150;
            input (x, y, 3) = (x - 7) / 32.f;
          }
    };
  p.fields.at ("radius") = 2.f;
  fill (25, 135);
  if (support_for (p, grid).radius >= 0
      || required_input (p, step, { 20, -7, 1, 1 }, .5) != step)
    return 1;
  const auto unbounded = apply (input);
  p.fields.at ("unbound") = false;
  const auto bounded = apply (input);
  _expect (unbounded (36, -7), 135, .02);
  _expect (bounded (36, -7), 100, .004);
  _expect (unbounded (22, -7, 1), 160);
  _expect (bounded (22, -7, 1), 128);
  _expect (bounded (22, -7, 2), -128);
  if (!(bounded (21, -7) > 25 && bounded (21, -7) < bounded (22, -7)
        && bounded (22, -7) < 100))
    return 2;
  for (int x = 7; x < 38; ++x)
    if (unbounded (x, -7, 3) != input (x, -7, 3)
        || bounded (x, -7, 3) != input (x, -7, 3))
      return 3;
  try
    {
      run (input.crop ({ 10, -8, 5, 3 }), step);
      return 4;
    }
  catch (const std::invalid_argument &)
    {
    }

  p.fields.at ("unbound") = true;
  auto flat = image_buffer::allocate ({ 0, 0, 2048, 17 }, lab);
  for (int y = 0; y < 17; ++y)
    for (int x = 0; x < 2048; ++x)
      for (int c = 0; c < 4; ++c)
        flat (x, y, c) = c == 3 ? .5f : 100.f;
  p.fields.at ("radius") = 500.f;
  const auto dc = apply (flat);
  for (int x = 0; x < 2048; ++x)
    _expect (dc (x, 8, 1), 100, .00002);

  // separable input. independent 1D convolutions use the impulse response
  // (n+1) exp(-1.695 n / sigma) of the repeated pole, with constant edges
  constexpr int f[]{ -1, 3, 0, 1, -2, 3, 2, -3, 1 };
  constexpr double reference[][9]{
    { -.033770950, .738383176, .626280754, .417924185, .311029903, .913748810,
      .671929774, -.068593890, .292760053 },
    { -2.728452694, 1.011883117, .330269278, .951312076, -2.669372842,
      .810885994, 2.985957086, -1.816151698, -.987924715 },
    { -.484858867, 1.391572557, -.187756387, .167551718, -1.309623129,
      1.300379518, .805257897, -1.778058497, .244667661 }
  };
  auto patch = image_buffer::allocate ({ 3, 5, 9, 9 }, lab);
  for (int y = 0; y < 9; ++y)
    for (int x = 0; x < 9; ++x)
      for (int c = 0; c < 4; ++c)
        patch (x + 3, y + 5, c) = c == 1 ? f[x] * f[y] : 0;
  p.fields.at ("radius") = 1.25f;
  for (int order : { 0, 1, 2 })
    {
      p.fields.at ("order") = order;
      const auto response = apply (patch);
      for (int y = 0; y < 9; ++y)
        for (int x = 0; x < 9; ++x)
          _expect (response (x + 3, y + 5, 1),
                   reference[order][x] * reference[order][y], .00001);
    }
  p.fields.at ("radius") = 2.f;
  p.fields.at ("order") = 0;
  algorithm = 1;
  if (support_for (p, grid).radius != 4
      || required_input (p, step, { 20, -7, 1, 1 }, .5)
             != pixel_rect{ 16, -11, 9, 9 })
    return 6;
  fill (25, 50);
  const auto bilateral = apply (input);
  // unit spatial bins and adjacent lightness bins. the five binomial
  // weights on the other side of the edge contribute 1/16 then 5/16
  _expect (bilateral (20, -7), 25 + 25. / 16);
  _expect (bilateral (21, -7), 25 + 5 * 25. / 16);
  _expect (bilateral (22, -7), 50 - 5 * 25. / 16);
  _expect (bilateral (23, -7), 50 - 25. / 16);
  fill (0, 135);
  const auto unclipped = apply (input);
  _expect (unclipped (7, -7, 1), 160);
  _expect (unclipped (37, -7), 135, .02);
  p.fields.at ("unbound") = false;
  p.fields.at ("saturation") = -2.f;
  const auto clipped = apply (input);
  _expect (clipped (7, -7), 0);
  _expect (clipped (7, -7, 1), -128);
  _expect (clipped (7, -7, 2), 128);
  _expect (clipped (37, -7), 135, .02);

  // the two curve lookups operate on the selected 16-bit bins
  fill (25, 75);
  p.fields.at ("contrast") = -2.f;
  p.fields.at ("brightness") = 1.f;
  const auto reversed = apply (input);
  const double high = 50 * (1 + std::sqrt (6.) / 3);
  _expect (reversed (7, -7),
           100 * std::sqrt (std::floor (65536 * high / 100) / 65536));
  _expect (reversed (37, -7),
           100 * std::sqrt (std::floor (65536 * (100 - high) / 100) / 65536));
  const auto scratch = operation_scratch (p, 31 * 13, grid);
  try
    {
      run_operation (
          input, { p, step, DT_COLORSPACE_LIN_REC709 }, backend::cpu,
          memory_budget (scratch + 31 * 13 * 4 * sizeof (float) - 1));
      return 7;
    }
  catch (const std::bad_alloc &)
    {
    }

  const pixel_rect bounds{ -9, 7, 67, 49 };
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 7; y < 56; ++y)
    for (int x = -9; x < 58; ++x)
      {
        for (int c = 0; c < 3; ++c)
          rgb (x, y, c) = float ((11 * x + 17 * y + 3 * c) % 51) / 50;
        rgb (x, y, 3) = .625f;
      }
  const pinned_source source (std::array<std::uint8_t, 1>{ 3 });
  edit image{};
  image.source = source.id ();
  image.stack
      = { { instance_id{ 1 }, defaults ("lowpass"), true, mask_id{ 2 } } };
  image.masks.emplace (mask_id{ 2 }, mask{ instance_id{ 1 }, .5f });
  auto &local = std::get<operation_values> (image.stack.front ().params);
  local.fields.at ("radius") = 3.5f;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, rgb };
  for (int choice : { 0, 1 })
    {
      local.fields.at ("algorithm") = choice;
      if (decode_edit (encode_edit (image)) != image)
        return 8;
      const auto request = capture_request (
          std::make_shared<const edit> (image), available, { bounds });
      const auto reference = evaluate_photo (request, original);
      tile_stats stats;
      const auto tiled = evaluate_tiled (request, original, budget,
                                         { 19, 17, false, &stats, device });
      if (choice == 0 && !stats.whole_frame)
        return 9;
      if (choice == 1
          && (stats.whole_frame || stats.tiles != 12
              || stats.max_input_pixels >= 67 * 49
              || (device != backend::cpu
                  && stats.device_tiles != stats.tiles)))
        return 10;
      for (int y = 7; y < 56; ++y)
        for (int x = -9; x < 58; ++x)
          for (int c = 0; c < 4; ++c)
            _expect (tiled.pixels (x, y, c), reference.pixels (x, y, c),
                     device == backend::cpu ? 1e-6 : .00012);
    }
  local.fields.at ("algorithm") = 2;
  if (valid_operation (local))
    return 11;
}
