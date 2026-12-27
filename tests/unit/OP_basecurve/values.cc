/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/basecurve/settings.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <format>
#include <source_location>
#include <stdexcept>

using namespace dt;
namespace
{
using params = ops::basecurve_settings;
void
_near (double actual, double expected, double tolerance = 5e-5,
       std::source_location site = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= tolerance))
    throw std::runtime_error (std::format ("line {}: {} instead of {}",
                                           site.line (), actual, expected));
}

image_buffer
_render (const operation_values &values, const image_buffer &input,
         backend target, std::optional<pixel_rect> frame = {})
{
  const auto op = present (bind_operation (values));
  const auto ctx = cases::context_of (input, frame, DT_COLORSPACE_LIN_REC2020);
  const auto count
      = std::size_t (input.bounds ().width) * input.bounds ().height;
  const auto budget
      = op.scratch (count, ctx.frame) + count * 4 * sizeof (float);
  const auto result = run_operation (
      input, op, ctx, target,
      memory_budget{ target == backend::cpu ? budget : 3 * budget });
  if (result.stats.target != target || result.stats.retry_code
      || result.pixels.bounds () != input.bounds ()
      || result.pixels.grid () != input.grid ())
    throw std::runtime_error ("wrong device or bounds");
  return result.pixels;
}

void
_context (backend target)
{
  // 568e41788a basecurve.c:1184 on black and white surrounds
  constexpr std::array full{ std::array{ .41998291, .41998291 },
                             std::array{ .42749676, .26782852 },
                             std::array{ .45292827, .33806932 } };
  constexpr std::array reduced{ std::array{ .41998291, .41998291 },
                                std::array{ .42955869, .34169340 },
                                std::array{ .45414308, .39494121 } };
  for (int preview : { 0, 1 })
    for (int surround : { 0, 1 })
      {
        auto image = image_buffer::allocate (
            { 0, 0, 128, 128 }, { color_model::rgb, channel_role::alpha },
            { preview ? .0625 : 1. });
        for (int y = 0; y < 128; ++y)
          for (int x = 0; x < 128; ++x)
            {
              for (int c = 0; c < 3; ++c)
                image (x, y, c) = (x >= 52 && x < 76 && y >= 52 && y < 76)
                                      ? .18f
                                      : float (surround);
              image (x, y, 3) = .6f;
            }
        for (int exposures : { 0, 1, 2 })
          {
            const params p{ .points = { { 0, 0 }, { .18, .42 }, { 1, 1 } },
                            .exposure_fusion = exposures,
                            .exposure_stops = exposures == 1 ? 2.f : 1.f,
                            .exposure_bias = exposures == 1 ? -.25f : 0.f };
            const auto result = _render (p, image, target);
            for (int c = 0; c < 3; ++c)
              _near (result (64, 64, c),
                     (preview ? reduced : full)[exposures][surround]);
            _near (result (64, 64, 3), .6f, 0);
            if (surround && !preview && exposures == 2)
              {
                _near (result (0, 0), .91744071);
                _near (result (127, 127), .96428609);
                _near (result (52, 52), .30855602);
              }
          }
      }
}

void
_tiles (backend target)
{
  const params p{ .exposure_fusion = 2 };
  constexpr pixel_rect frame{ -37, 13, 287, 211 };
  constexpr double scale = .03125;
  auto image = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha }, { scale });
  for (int y = 13; y < 224; ++y)
    for (int x = -37; x < 250; ++x)
      for (int c = 0; c < 4; ++c)
        image (x, y, c) = float ((71 * x + 29 * y + 61 * c) & 255) / 180;
  const pixel_rect strip{ -9, 18, 5, 9 }, edge{ -7, 25, 3, 2 };
  const auto needed = cases::needs (p, strip, edge, scale);
  const auto frame_pixels = std::size_t (frame.width) * frame.height;
  params two = p;
  two.exposure_fusion = 1;
  if (cases::scratch (p, frame_pixels, frame)
          > (65536 + 16 * frame_pixels) * sizeof (float)
      || cases::scratch (p, frame_pixels, frame)
             != cases::scratch (two, frame_pixels, frame))
    throw std::runtime_error ("unbounded exposure storage");
  const auto complete = _render (p, image.crop (strip), target);
  const auto partial = _render (p, image.crop (needed), target, strip);
  for (int c = 0; c < 4; ++c)
    _near (partial (-7, 26, c), complete (-7, 26, c), 2e-6);

  const auto whole = _render (p, image, target);
  for (pixel_rect window :
       std::array<pixel_rect, 4>{ { { -37, 13, 32, 25 },
                                    { 54, 65, 35, 37 },
                                    { 219, 184, 31, 40 },
                                    { 215, 14, 35, 32 } } })
    {
      const auto need = cases::needs (p, frame, window, scale);
      if (need == frame || (need.x - frame.x) % 8 || (need.y - frame.y) % 8)
        throw std::runtime_error ("pyramid alignment");
      const auto tile = _render (p, image.crop (need), target, frame);
      for (int y = window.y; y < window.y + window.height; ++y)
        for (int x = window.x; x < window.x + window.width; ++x)
          for (int c = 0; c < 4; ++c)
            _near (tile (x, y, c), whole (x, y, c), 2e-6);
    }
}
}
int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const auto &spec = operation ("basecurve");
  if (spec.order != 44 || spec.presets.size () != 32
      || defaults ("basecurve") != operation_values (params{}))
    return 1;
  for (auto &preset : spec.presets)
    {
      const operation_values values (spec.name, preset.fields);
      edit image{};
      image.stack = { { instance_id{ 1 }, values } };
      if (*decode_edit (encode_edit (cases::valid (image))) != image)
        return 2;
      const auto p = values.as<params> ();
      if (p.exposure_fusion || p.preserve_colors != 1 || p.exposure_bias != 1
          || p.exposure_stops != 1)
        return 3;
    }
  const auto matches = [&] (const params &p, std::string_view label)
    {
      return std::ranges::any_of (
          spec.presets,
          [&] (const auto &preset)
            {
              return preset.label == label
                     && preset.fields == operation_values (p).fields;
            });
    };
  using ops::basecurve_defaults;
  if (!matches (basecurve_defaults ("other", "", false, true), "neutral")
      || !matches (
          basecurve_defaults ("Canon", "EOS 5D Mark IV", false, false),
          "canon eos like alternate")
      || !matches (basecurve_defaults ("Canon", "Canon EOS 6D", false, false),
                   "canon eos like")
      || !matches (basecurve_defaults ("Canon", "Canon EOS 6D", false, true),
                   "Canon EOS 6D")
      || !matches (basecurve_defaults ("Canon", "Canon EOS 6D", true, true),
                   "cubic spline")
      || !matches (
          basecurve_defaults ("Nikon Corporation", "Nikon D750", false, true),
          "nikon like")
      || !matches (basecurve_defaults ("Nikon", "D5100", false, true,
                                       "Nikon Corporation", "Nikon D5100"),
                   "Nikon D5100")
      || !matches (
          basecurve_defaults ("OLYMPUS CORPORATION", "E-M10", false, false),
          "olympus like alternate"))
    return 6;
  auto image = image_buffer::allocate (
      { -5, 7, 1, 1 }, { color_model::rgb, channel_role::alpha });
  constexpr double r = .25, g = .125, b = .375, sum = r + g + b,
                   square = r * r + g * g + b * b;
  image (-5, 7, 0) = r;
  image (-5, 7, 1) = g;
  image (-5, 7, 2) = b;
  image (-5, 7, 3) = .75f;
  const std::array norms{ .27904056 * r + .67534734 * g + .0456121 * b,
                          b,
                          sum / 3,
                          sum,
                          std::sqrt (square),
                          (r * r * r + g * g * g + b * b * b) / square };
  params p{ .points = { { 0, .125 }, { 1, .625 } } };
  for (int i = 0; i <= 6; i++)
    {
      p.preserve_colors = i;
      auto out = _render (p, image, target);
      for (int c = 0; c < 3; c++)
        {
          const auto sample = image (-5, 7, c);
          _near (out (-5, 7, c),
                 .5 * sample + .125 * (i ? sample / norms[i - 1] : 1));
        }
      _near (out (-5, 7, 3), .75, 0);
    }
  p.points = { { 0, 0 }, { .5, .5 } };
  p.preserve_colors = 0;
  image (-5, 7, 0) = -.1f;
  image (-5, 7, 1) = .75f;
  image (-5, 7, 2) = 1.5f;
  const auto extended = _render (p, image, target);
  _near (extended (-5, 7, 0), 0, 0);
  _near (extended (-5, 7, 1), .5);
  _near (extended (-5, 7, 2), 1.5, .0003);
  p.exposure_fusion = 2;
  auto tiny = _render (p, image, target);
  _near (tiny (-5, 7, 3), .75, 0);
  if (!std::isfinite (tiny (-5, 7)))
    return 4;
  p.points = { { 0, 0 }, { .5, 1 }, { .5, .2 } };
  if (valid_operation (p))
    return 5;
  _context (target);
  _tiles (target);
}
