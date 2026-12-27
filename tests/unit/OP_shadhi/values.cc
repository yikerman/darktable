/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <source_location>

using namespace dt;

static void
_expect (float value, double expected, double tolerance = .001,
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
  const memory_budget budget (8 * 1024 * 1024);
  auto p = defaults ("shadhi");
  if (p.get ("whitepoint") != 0 || p.get ("shadows") != 50
      || p.get ("highlights") != -50 || p.get ("radius") != 100
      || p.get ("compress") != 50 || p.get ("shadows_ccorrect") != 100
      || p.get ("highlights_ccorrect") != 50
      || p.get<int> ("shadhi_algo") != 1)
    return 1;

  const pixel_rect bounds{ -9, 7, 67, 49 };
  auto lab = image_buffer::allocate (
      bounds, { color_model::lab, channel_role::alpha }, { .5 });
  const auto apply = [&] ()
    {
      const auto result = cases::apply (p, lab, device, budget);
      if (result.stats.target != device
          || result.pixels.grid () != lab.grid ())
        throw std::runtime_error (
            "unexpected shadows and highlights execution");
      return result.pixels;
    };
  p.fields.at ("radius") = 6.f;
  p.fields.at ("compress") = 20.f;
  // a flat field has its own lightness as the base. two overlay passes
  // per tone use strengths 1 and .96 at +/-70 (shadhi.c:424-486)
  for (int mode : { 0, 1 })
    for (float lightness : { 25.f, 75.f })
      for (float sign : { 1.f, -1.f })
        {
          p.fields.at ("shadhi_algo") = mode;
          p.fields.at ("shadows") = 70.f * sign;
          p.fields.at ("highlights") = -70.f * sign;
          for (int y = 7; y < 56; ++y)
            for (int x = -9; x < 58; ++x)
              {
                lab (x, y, 0) = lightness;
                lab (x, y, 1) = 20;
                lab (x, y, 2) = -12;
                lab (x, y, 3) = (x + 9) / 67.f;
              }
          const double expected_l = lightness == 25
                                        ? (sign > 0 ? 47.4582056 : 10.3292212)
                                        : (sign > 0 ? 52.5417944 : 89.6707788);
          p.fields.at ("shadows_ccorrect") = 100.f;
          p.fields.at ("highlights_ccorrect") = 50.f;
          const auto initial = apply ();
          const double expected_a = lightness == 25
                                        ? (sign > 0 ? 30.1493103 : 22.2747207)
                                        : (sign > 0 ? 22.6657071 : 16.7488001);
          _expect (initial (24, 31), expected_l);
          _expect (initial (24, 31, 1), expected_a);
          _expect (initial (24, 31, 2), -.6 * expected_a);
          p.fields.at ("highlights_ccorrect") = 0.f;
          const auto no_highlight_color = apply ();
          _expect (no_highlight_color (24, 31), expected_l);
          const double changed_a = lightness == 25
                                       ? (sign > 0 ? 30.2251278 : 22.3302479)
                                       : (sign > 0 ? 16.3434116 : 11.9020867);
          _expect (no_highlight_color (24, 31, 1), changed_a);
          p.fields.at ("shadows_ccorrect") = 0.f;
          const auto no_color = apply ();
          _expect (no_color (24, 31), expected_l);
          const double no_color_a = lightness == 25
                                        ? (sign > 0 ? 16.1412945 : 11.9615377)
                                        : (sign > 0 ? 16.4560364 : 11.9523279);
          _expect (no_color (24, 31, 1), no_color_a);
          for (int x = -9; x < 58; ++x)
            _expect (no_color (x, 31, 3), lab (x, 31, 3), 0);
        }

  // at white the mask tends to zero. a quarter-strength overlay scales
  // the distance to white by 1.25 below white and .75 above it
  p.fields.at ("shadows") = 0.f;
  p.fields.at ("highlights") = -25.f;
  p.fields.at ("highlights_ccorrect") = 100.f;
  for (int y = 7; y < 56; ++y)
    for (int x = -9; x < 58; ++x)
      lab (x, y, 0) = 99.99985f;
  lab (25, 31, 0) = std::nextafter (100.f, 0.f);
  lab (26, 31, 0) = 100.f;
  lab (27, 31, 0) = std::nextafter (100.f, 101.f);
  const auto near_white = apply ();
  const double step = (100. - lab (25, 31)) / 100. / 1e-6;
  _expect (near_white (24, 31, 1), 20 * (.75 + .25 * 1.25));
  _expect (near_white (25, 31, 1), 20 * (.75 + .25 * 1.25 * step));
  _expect (near_white (26, 31, 1), 20 * .75);
  _expect (near_white (27, 31, 1), 20 * (.75 + .25 * .75 * step));

  p.fields.at ("highlights") = 0.f;
  p.fields.at ("whitepoint") = 10.f;
  for (int x = -9; x < 58; ++x)
    lab (x, 31, 0) = (x - 24) * 4.f;
  const auto shifted = apply ();
  for (int x = -9; x < 58; ++x)
    {
      const float l = lab (x, 31);
      _expect (shifted (x, 31), l > 0 ? l / .9 : l);
      _expect (shifted (x, 31, 1), 20, 0);
    }
  p.fields.at ("whitepoint") = 0.f;
  _expect (apply () (42, 31), lab (42, 31), 0);
  p.fields.at ("shadhi_algo") = 2;
  if (valid_operation (p))
    return 2;

  // the patterned retirement fixture also exercises the two different masks
  // against the pinned module's measured output, at its first swatch
  lab = image_buffer::allocate ({ 0, 0, 128, 128 },
                                { color_model::lab, channel_role::alpha });
  constexpr float swatch_l[]{ 25, 75, 50, 50, 50, 50, 50, 50 };
  constexpr float swatch_a[]{ 20, 20, 8, 40, 0, 0, 0, -20 };
  constexpr float swatch_b[]{ 0, 0, 0, 0, 20, -20, 0, 0 };
  for (int y = 0; y < 128; ++y)
    for (int x = 0; x < 128; ++x)
      {
        lab (x, y, 0) = swatch_l[x / 16];
        lab (x, y, 1) = swatch_a[x / 16];
        lab (x, y, 2) = swatch_b[x / 16];
        lab (x, y, 3) = 1;
      }
  p.fields.at ("shadows") = 70.f;
  p.fields.at ("highlights") = -70.f;
  for (int mode : { 0, 1 })
    {
      p.fields.at ("shadhi_algo") = mode;
      p.fields.at ("shadows_ccorrect") = 100.f;
      p.fields.at ("highlights_ccorrect") = 50.f;
      const auto initial = apply ();
      const double lightness = mode == 0 ? 41.56136 : 45.63768;
      _expect (initial (8, 64), lightness, .01);
      _expect (initial (8, 64, 1), mode == 0 ? 25.91014 : 28.63902, .01);
      p.fields.at ("shadows_ccorrect") = 0.f;
      p.fields.at ("highlights_ccorrect") = 0.f;
      const auto no_color = apply ();
      _expect (no_color (8, 64), lightness, .01);
      _expect (no_color (8, 64, 1), mode == 0 ? 17.90075 : 16.71844, .01);
    }

  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 7; y < 56; ++y)
    for (int x = -9; x < 58; ++x)
      {
        for (int c = 0; c < 3; ++c)
          rgb (x, y, c)
              = .05f + float ((11 * (x + 9) + 17 * y + 3 * c) % 51) / 50;
        rgb (x, y, 3) = .625f;
      }
  const pinned_source source (std::array<std::uint8_t, 1>{ 3 });
  edit image{};
  image.source = source.id ();
  image.stack
      = { { instance_id{ 1 }, defaults ("shadhi"), true, mask_id{ 2 } } };
  image.masks.emplace (mask_id{ 2 }, mask{ instance_id{ 1 }, .5f });
  auto &local = image.stack.front ().params;
  local.fields.at ("radius") = 6.f;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, rgb };
  for (int mode : { 0, 1 })
    {
      local.fields.at ("shadhi_algo") = mode;
      if (*decode_edit (encode_edit (cases::valid (image))) != image)
        return 3;
      const auto request
          = capture_request (cases::valid (image), available, { bounds });
      const auto reference = evaluate_photo (request, original);
      tile_stats stats;
      const auto tiled = evaluate_tiled (request, original, budget,
                                         { 19, 17, false, &stats, device });
      if (mode == 0 && !stats.whole_frame)
        return 4;
      if (mode == 1
          && (stats.whole_frame || stats.tiles != 12
              || stats.max_input_pixels >= 67 * 49
              || (device != backend::cpu
                  && stats.device_tiles != stats.tiles)))
        return 5;
      for (int y = 7; y < 56; ++y)
        for (int x = -9; x < 58; ++x)
          for (int c = 0; c < 4; ++c)
            _expect (tiled.pixels (x, y, c), reference.pixels (x, y, c),
                     device == backend::cpu ? 3e-6 : .00012);
    }
}
