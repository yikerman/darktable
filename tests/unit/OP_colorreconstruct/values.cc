/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/colorreconstruct/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_expect (float value, double reference, double tolerance = 2e-5,
         std::source_location at = std::source_location::current ())
{
  if (!(std::abs (value - reference) <= tolerance))
    {
      std::fprintf (stderr, "line %u got %.9g expected %.9g ± %.6g\n",
                    at.line (), value, reference, tolerance);
      std::abort ();
    }
}

static constexpr pixel_rect frame{ -9, 13, 128, 128 };

static image_buffer
_patch (float a, float b, sample_grid grid = {})
{
  auto input = image_buffer::allocate (
      frame, { color_model::lab, channel_role::alpha }, grid);
  for (int j = 0; j < frame.height; ++j)
    for (int i = 0; i < frame.width; ++i)
      {
        const auto x = i + frame.x, y = j + frame.y;
        const bool clipped = i >= 58 && i < 71 && j >= 58 && j < 71;
        input (x, y, 0) = clipped ? 106 : 77;
        input (x, y, 1) = clipped ? 0 : a;
        input (x, y, 2) = clipped ? 0 : b;
        input (x, y, 3) = ((i + j) % 9) / 8.f;
      }
  return input;
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (64 << 20);
  if (defaults ("colorreconstruct").as<colorreconstruct_settings> ().hue
          != .66f
      || !operation ("colorreconstruct").presets.empty ())
    return 1;

  colorreconstruct_settings p{ 85, 12, 40 };
  const auto apply = [&] (const image_buffer &input)
    {
      auto result = cases::apply (p, input, target, budget);
      if (result.stats.target != target
          || result.pixels.grid () != input.grid ()
          || result.pixels.bounds () != input.bounds ()
          || result.pixels.format () != input.format ())
        throw std::runtime_error ("unexpected color reconstruction dispatch");
      const auto r = input.bounds ();
      for (int y = r.y; y < r.y + r.height; ++y)
        for (int x = r.x; x < r.x + r.width; ++x)
          {
            _expect (result.pixels (x, y, 0), input (x, y, 0), 0);
            _expect (result.pixels (x, y, 3), input (x, y, 3), 0);
          }
      return result.pixels;
    };

  const int x = frame.x + 64, y = frame.y + 64;
  for (float sign : { -1.f, 1.f })
    for (double scale : { .5, 1. })
      {
        const auto image = _patch (24 * sign, 7 * sign, { scale });
        const auto result = apply (image);
        // every donor has the same ratios, so all interpolation weights cancel
        _expect (result (x, y, 1), 24. * sign * 106 / 77);
        _expect (result (x, y, 2), 7. * sign * 106 / 77);
        _expect (result (x + 7, y, 1), 24 * sign, 0);
      }

  auto image = _patch (24, 0);
  p.range = 0;
  _expect (apply (image) (x, y, 1), 0, 0);
  p.range = 40;
  p.spatial = 0;
  _expect (apply (image) (x, y, 1), 0, 0);
  p.spatial = 12;

  auto two = _patch (0, 0);
  for (int j = frame.y; j < frame.y + frame.height; ++j)
    for (int i = frame.x; i < frame.x + frame.width; ++i)
      two (i, j, 0) = 106;
  for (int donor : { x + 1, x + 2 })
    two (donor, y - 1, 0) = 80;
  two (x + 1, y - 1, 1) = -10;
  two (x + 2, y - 1, 1) = 30;
  // both donors splat to the same node, so only their precedence differs
  _expect (apply (two) (x, y, 1), 106. / 80 * (-10 + 30) / 2);
  p.precedence = color_precedence::chroma;
  _expect (apply (two) (x, y, 1), 106. / 80 * (-10 * 10 + 30 * 30) / 40);
  p.precedence = color_precedence::hue;
  p.hue = 0;
  // linear Rec.709 red has Lab hue 40.85°, from its D50 matrix column
  constexpr double red_hue = .71295;
  constexpr double pi = 3.141592653589793;
  const auto weight = [] (double angle)
    { return std::exp (-8 * angle * angle / (pi * pi)); };
  const auto positive = weight (red_hue), negative = weight (pi - red_hue);
  _expect (apply (two) (x, y, 1),
           106. / 80 * (-10 * negative + 30 * positive)
               / (negative + positive),
           .002);
  const auto red = apply (two) (x, y, 1);
  p.hue = 1;
  _expect (apply (two) (x, y, 1), red);
  p.hue = .5f;
  if (apply (two) (x, y, 1) >= 0)
    return 2;

  const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  edit photo{};
  photo.source = source.id ();
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = frame;
  facts.working = photo.working;
  // linear RGB at L*=106 inside the same 13x13 square
  auto rgb = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  for (int j = frame.y; j < frame.y + frame.height; ++j)
    for (int i = frame.x; i < frame.x + frame.width; ++i)
      {
        const bool clipped = image (i, j, 0) == 106;
        rgb (i, j, 0) = clipped ? 1.163f : .78f;
        rgb (i, j, 1) = clipped ? 1.163f : .44f;
        rgb (i, j, 2) = clipped ? 1.163f : .53f;
        rgb (i, j, 3) = image (i, j, 3);
      }
  const decoded_image original{ source.id (), facts, rgb };
  p.precedence = color_precedence::none;
  const instance_id id{ 1 };
  const mask_id mask_key{ 1 };
  photo.stack = { { id, p } };
  const auto render = [&]
    {
      return evaluate_photo (
          capture_request (cases::valid (photo), resources, { frame }),
          original);
    };
  const auto full = render ();
  if (full.pixels (x, y, 0) < 1.3f)
    return 3;
  photo.masks.emplace (mask_key, mask{ id, .5f });
  photo.stack.front ().coverage = mask_key;
  auto encoded = encode_edit (cases::valid (photo));
  auto saved = cases::valid (*decode_edit (encoded));
  if (*saved != photo)
    return 4;
  const auto request = capture_request (saved, resources, { frame });
  const auto whole = evaluate_photo (request, original);
  {
    tile_stats stats;
    const auto tiled = evaluate_tiled (request, original, budget,
                                       { 17, 17, false, &stats, target });
    if (stats.tiles <= 1 || stats.whole_frame
        || (target != backend::cpu && stats.device_tiles != stats.tiles))
      return 5;
    for (int c = 0; c < 4; ++c)
      _expect (whole.pixels (x, y, c),
               (double (rgb (x, y, c)) + full.pixels (x, y, c)) / 2);
    for (int j = frame.y; j < frame.y + frame.height; ++j)
      for (int i = frame.x; i < frame.x + frame.width; ++i)
        for (int c = 0; c < 4; ++c)
          _expect (tiled.pixels (i, j, c), whole.pixels (i, j, c), 4e-5);
  }
  if (budget.used () || !cases::scratch (p, 128 * 128, frame))
    return 7;

  auto invalid = operation_values (p);
  invalid.fields.at ("precedence") = std::int32_t (3);
  return valid_operation (invalid) ? 8 : 0;
}
