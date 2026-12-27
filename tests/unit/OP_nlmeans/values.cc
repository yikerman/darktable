/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/nlmeans/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/operations.h"

#include <cmath>
#include <cstdio>
#include <numeric>
#include <random>
#include <source_location>

using namespace dt;
using ops::nlmeans_settings;

static void
_expect (double actual, double expected, double limit = 1e-4,
         std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= limit))
    {
      std::fprintf (stderr, "line %u: %g is outside %g +/- %g\n", at.line (),
                    actual, expected, limit);
      std::abort ();
    }
}

static double
_weight (double distance)
{
  // linear interpolation between adjacent powers of two
  const int whole = int (distance);
  return std::ldexp (1 - (distance - whole) / 2, -whole);
}

static std::array<double, 3>
_pixel (const image_buffer &input, int x, int y, nlmeans_settings p)
{
  const auto frame = input.bounds ();
  const auto reflect = [] (int i, int min, int n)
    {
      if (n == 1)
        return min;
      const int end = n - 1;
      const int folded = std::abs (i - min) % (2 * end);
      return min + std::min (folded, 2 * end - folded);
    };
  const auto sample = [&] (int i, int j, int c)
    {
      return input (reflect (i, frame.x, frame.width),
                    reflect (j, frame.y, frame.height), c);
    };
  const float scale = float (std::min (input.grid ().scale, 2.));
  const int patch = int (std::ceil (p.radius * scale));
  const int search = int (std::ceil (7 * scale));
  double total = 0;
  std::array<double, 3> weighted{};
  for (int j = -search; j <= search; ++j)
    for (int i = -search; i <= search; ++i)
      {
        const int u = int (i * scale), v = int (j * scale);
        double distance = 0;
        for (int row = y - patch; row <= y + patch; ++row)
          for (int col = x - patch; col <= x + patch; ++col)
            for (int c = 0; c < 3; ++c)
              {
                const double delta = (double (sample (col, row, c))
                                      - sample (col + u, row + v, c))
                                     / (c ? 512 : 120);
                distance += delta * delta;
              }
        const double w = _weight (distance * 3000 / (1 + p.strength));
        total += w;
        for (int c = 0; c < 3; ++c)
          weighted[c] += w * sample (x + u, y + v, c);
      }
  for (int c = 0; c < 3; ++c)
    weighted[c]
        = std::lerp (double (input (x, y, c)), weighted[c] / total,
                     double (std::max (.0001f, c ? p.chroma : p.luma)));
  return weighted;
}

static double
_chroma_sd (const image_buffer &image)
{
  double sum = 0, squares = 0;
  for (int y = 16; y < 48; ++y)
    for (int x = 16; x < 112; ++x)
      {
        const double a = image (x, y, 1);
        sum += a;
        squares += a * a;
      }
  constexpr int n = 32 * 96;
  return std::sqrt (squares / n - (sum / n) * (sum / n));
}

int
main (int argc, char **argv)
{
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  constexpr sample_format lab{ color_model::lab, channel_role::alpha };
  const memory_budget budget (12 * 1024 * 1024);
  const auto apply = [&] (nlmeans_settings p, const image_buffer &input)
    {
      auto result = cases::apply (operation_values (p), input, device, budget);
      if (result.stats.target != device || result.pixels.format () != lab
          || result.pixels.bounds () != input.bounds ()
          || result.pixels.grid () != input.grid ())
        std::abort ();
      return result.pixels;
    };

  const auto &spec = operation ("nlmeans");
  const auto values = defaults (spec.name);
  if (values.fields.size () != 4 || values.get ("radius") != 2
      || values.get ("strength") != 50 || values.get ("luma") != .5f
      || values.get ("chroma") != 1 || spec.order != 29
      || spec.reads != picture::rgb || spec.gives != picture::rgb
      || spec.version () != 1 || !spec.presets.empty ()
      || std::string_view (spec.aliases) != "denoise (non-local means)"
      || cases::reach (values, 128, 128, .25) != 0
      || cases::reach (values, 128, 128, .5) != 3
      || cases::reach (values, 128, 128) != 9
      || cases::reach (values, 128, 128, 3) != 32)
    return 1;

  constexpr pixel_rect strip{ -5, 12, 17, 1 };
  for (double scale : { .125, .5, 1., 3. })
    {
      auto input = image_buffer::allocate (strip, lab, { scale });
      for (int x = strip.x; x < strip.x + strip.width; ++x)
        {
          input (x, 12, 0) = x < 0 ? -8 : (x < 5 ? 13 : 104);
          input (x, 12, 1) = x * 1.25f;
          input (x, 12, 2) = -x * 3.f;
          input (x, 12, 3) = (x - strip.x) / 20.f;
        }
      for (const nlmeans_settings p :
           { nlmeans_settings{ 0, 0, 1, 0 },
             nlmeans_settings{ 10, 100000, 1, 1 },
             nlmeans_settings{ 2.25f, 35, .7f, .2f } })
        {
          const auto out = apply (p, input);
          for (int x = strip.x; x < strip.x + strip.width; ++x)
            {
              const auto expected = _pixel (input, x, 12, p);
              for (int c = 0; c < 3; ++c)
                _expect (out (x, 12, c), expected[c], 4e-4);
              _expect (out (x, 12, 3), input (x, 12, 3), 0);
            }
        }
    }

  // same star geometry and noise seed as the pinned retirement comparison
  constexpr pixel_rect field{ 0, 0, 128, 128 };
  auto input = image_buffer::allocate (field, lab);
  std::mt19937 generator (134);
  std::normal_distribution<float> noise;
  for (int y = 0; y < field.height; ++y)
    for (int x = 0; x < field.width; ++x)
      {
        input (x, y, 0) = 15 + 1.25f * noise (generator);
        input (x, y, 1) = 2 * noise (generator);
        input (x, y, 2) = 2 * noise (generator);
        input (x, y, 3) = (x + y) / 255.f;
      }
  for (int y = 62; y <= 64; ++y)
    for (int x = 62; x <= 64; ++x)
      {
        input (x, y, 0) = x == 63 && y == 63 ? 24 : 18;
        input (x, y, 1) = input (x, y, 2) = 0;
      }
  constexpr nlmeans_settings chroma{ 2, 50, 0, 1 }, luma{ 2, 50, 1, 0 };
  const auto chroma_only = apply (chroma, input);
  const auto luma_only = apply (luma, input);
  _expect (chroma_only (63, 63), 24, .001);
  if (!(luma_only (63, 63) < 16 && _chroma_sd (chroma_only) < .3
        && _chroma_sd (luma_only) > 1.8))
    return 2;
  for (const auto &[x, y] : { std::pair{ 0, 0 },
                              { 127, 127 },
                              { 63, 63 },
                              { 69, 63 },
                              { 70, 63 },
                              { 71, 63 } })
    for (const auto &[p, out] :
         { std::pair{ chroma, chroma_only }, { luma, luma_only } })
      {
        const auto expected = _pixel (input, x, y, p);
        for (int c = 0; c < 3; ++c)
          _expect (out (x, y, c), expected[c]);
      }
  // every star sample is outside the dependency region at this distance
  const auto far = cases::needs (values, field, { 74, 63, 1, 1 });
  if (far.x <= 64)
    return 3;
  const auto far_sample = apply (luma, input.crop (far));
  _expect (far_sample (74, 63), luma_only (74, 63));

  constexpr pixel_rect bounds{ 0, 0, 53, 37 };
  auto rgb = image_buffer::allocate (
      bounds, { color_model::rgb, channel_role::alpha });
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      {
        rgb (x, y, 0) = .02f + .002f * ((3 * x + 7 * y) % 17);
        rgb (x, y, 1) = .025f;
        rgb (x, y, 2) = .019f + .001f * ((7 * x + 3 * y) % 13);
        rgb (x, y, 3) = .375f;
      }
  pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  edit image{};
  image.source = source.id ();
  image.stack
      = { { instance_id{ 1 }, operation_values (luma), true, mask_id{ 2 } } };
  image.masks.emplace (mask_id{ 2 }, mask{ instance_id{ 1 }, .5f });
  if (*decode_edit (encode_edit (cases::valid (image))) != image)
    return 4;
  revision_resources available;
  available.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::tiff;
  facts.full = facts.active = bounds;
  facts.working = image.working;
  const decoded_image original{ source.id (), facts, rgb };
  const auto request
      = capture_request (cases::valid (image), available, { bounds });
  const auto masked = evaluate_photo (request, original);
  tile_stats stats;
  const auto tiled = evaluate_tiled (request, original, budget,
                                     { 16, 11, false, &stats, device });
  if (stats.tiles != 16 || stats.whole_frame
      || (device != backend::cpu && stats.device_tiles != stats.tiles))
    return 5;
  image.stack[0].coverage.reset ();
  image.masks.clear ();
  const auto full = evaluate_photo (
      capture_request (cases::valid (image), available, { bounds }), original);
  if (!(std::abs (full.pixels (25, 18) - rgb (25, 18)) > 1e-4))
    return 6;
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      {
        for (int c = 0; c < 3; ++c)
          {
            _expect (masked.pixels (x, y, c),
                     std::midpoint (rgb (x, y, c), full.pixels (x, y, c)));
            _expect (tiled.pixels (x, y, c), masked.pixels (x, y, c));
          }
        _expect (tiled.pixels (x, y, 3), rgb (x, y, 3), 0);
      }
  auto bad = values;
  bad.fields.at ("strength") = 100001.f;
  if (valid_operation (bad))
    return 7;
}
