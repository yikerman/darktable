/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/rawdenoise/settings.h"
#include "runtime/photo.h"
#include "tests/unit/OP_demosaic/fixtures.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location here = std::source_location::current ())
{
  if (!ok)
    {
      std::cerr << here.file_name () << ':' << here.line () << '\n';
      std::exit (1);
    }
}

static void
_compare (const image_buffer &a, const image_buffer &b, pixel_rect area,
          float limit = 0)
{
  for (int y = area.y; y < area.y + area.height; ++y)
    for (int x = area.x; x < area.x + area.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        _check (std::abs (a (x, y, c) - b (x, y, c)) <= limit);
}

static void
_stack (input_facts facts, const image_buffer &image)
{
  facts.white = 1;
  const pinned_source source (std::array<std::uint8_t, 1>{ 7 });
  const decoded_image original{ source.id (), facts, image };
  const auto initial = initial_edit (original);
  const auto id = instance_id{ 42 };
  rawdenoise_settings p;
  p.threshold = .05f;
  p.bands[3][0] = .7f;
  _check (std::ranges::none_of (
      initial->stack, [] (const instance &item)
        { return item.params.is<rawdenoise_settings> (); }));
  const auto off = present (insert_default (*initial, { id, p, false }));
  const auto active = present (insert_default (*initial, { id, p, true }));
  const auto saved = decode_edit (encode_edit (active));
  _check (*saved == *active);
  _check (find_instance (*saved, id)->params.as<rawdenoise_settings> () == p);
  const auto index = [&] (std::string_view name)
    {
      return std::ranges::find_if (saved->stack, [name] (const instance &i)
                                     { return i.params.name == name; });
    };
  _check (index ("rawprepare") < index ("rawdenoise")
          && index ("rawdenoise") < index ("demosaic"));
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto render = [&] (const valid_edit &edit, const decoded_image &photo)
    {
      const render_options options{ .region = { 0, 0, facts.active.width,
                                                facts.active.height } };
      return evaluate_photo (capture_request (edit, resources, options), photo)
          .pixels;
    };
  auto before = render (initial, original), disabled = render (off, original),
       after = render (saved, original);
  _compare (before, disabled, before.bounds ());
  _check (std::abs (before (88, 75) - after (88, 75)) > 1e-4f);

  facts.black = { 128, 160, 192, 224 };
  facts.white = 4096;
  auto codes = image_buffer::allocate (facts.full, image.format ());
  const auto r = facts.full;
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      {
        const float black = facts.black[(y % 2) * 2 + x % 2];
        codes (x, y) = black + image (x, y) * (facts.white - black);
      }
  _compare (after, render (saved, { source.id (), facts, codes }),
            after.bounds (), 1e-6f);
}

static void
_sensor (backend target, bool fuji)
{
  input_facts facts{};
  facts.full = facts.active = { 5, 3, 177, 151 };
  facts.decoder = fuji ? image_decoder::xtrans : image_decoder::bayer;
  facts.cfa = { { 0, 1, 1, 2 } };
  if (fuji)
    facts.xtrans = cases::fuji;
  const auto frame = facts.active;
  constexpr sample_format sensor{ color_model::none, channel_role::sensor };
  auto input = image_buffer::allocate (frame, sensor);
  auto zoomed = image_buffer::allocate (frame, sensor, { .scale = .5 });
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x)
      zoomed (x + frame.x, y + frame.y) = input (x + frame.x, y + frame.y)
          = (x < 88 ? .125f : .75f)
            + ((x * 43 + y * 19 + x * y * 7) % 53 - 26) / 128.f;
  const auto run = [&] (const image_buffer &image, rawdenoise_settings p)
    {
      const operation_context context{
        .frame = { tag<space::input> (frame), image.grid ().scale, &facts },
        .window = tag<space::output> (image.bounds ()),
        .working = DT_COLORSPACE_LIN_REC709
      };
      const auto result
          = run_operation (image, present (bind_operation (p)), context,
                           target, memory_budget (SIZE_MAX));
      _check (result.stats.target == target && result.stats.retry_code == 0
              && result.pixels.grid () == image.grid ());
      return result.pixels;
    };
  _compare (input, run (input, { .threshold = 0 }), frame);
  // 568e41788a src/iop/rawdenoise.c:207-457 with the CFA shifted by (5,3)
  // at 0.01 and 0.05, then 0.05 with only the finest red knot at 0.75
  constexpr std::array sites{ 0,
                              1,
                              176,
                              177,
                              178,
                              177 * 75 + 87,
                              177 * 75 + 88,
                              177 * 75 + 89,
                              177 * 76 + 88,
                              177 * 149 + 30,
                              177 * 151 - 1 };
  constexpr std::array expected{
    std::array{ 4.57383212e-05f, 0.245539472f, 0.863514662f, 0.0679866001f,
                0.0473932922f, 0.035945002f, 0.9282673f, 0.812668264f,
                0.92055738f, 0.000164223427f, 0.686016321f },
    std::array{ 0.00114345399f, 0.20268859f, 0.819590449f, 0.0586329401f,
                0.0462559685f, 0.0580095574f, 0.832120121f, 0.722876012f,
                0.824821413f, 0.00410560472f, 0.675027192f },
    std::array{ 0.00114345399f, 0.20268859f, 0.819590449f, 0.0586329401f,
                0.0462559685f, 0.162712038f, 0.832120121f, 0.524190307f,
                0.824821413f, 0.00410560472f, 0.675027192f },
    std::array{ 7.49788887e-05f, 0.246700406f, 0.851189613f, 0.07159587f,
                0.049038928f, 0.035945002f, 0.9282673f, 0.812668264f,
                0.92055738f, 0.000135605776f, 0.7043221f },
    std::array{ 0.00109999685f, 0.204699606f, 0.780099094f, 0.0768454f,
                0.0624013022f, 0.0580095574f, 0.832120121f, 0.728795111f,
                0.824821413f, 0.00339015131f, 0.747221947f },
    std::array{ 0.0382947065f, 0.204699606f, 0.780099094f, 0.0768454f,
                0.0624013022f, 0.139872238f, 0.832120121f, 0.728795111f,
                0.824821413f, 0.00339015131f, 0.747221947f },
  };
  for (int i = 0; i < 3; ++i)
    {
      rawdenoise_settings p;
      if (i > 0)
        p.threshold = .05f;
      if (i == 2)
        p.bands[1][4] = .75f;
      const auto whole = run (input, p);
      _compare (whole, run (zoomed, p), frame);
      for (std::size_t k = 0; k < sites.size (); ++k)
        _check (std::abs (whole (frame.x + sites[k] % frame.width,
                                 frame.y + sites[k] / frame.width)
                          - expected[3 * fuji + i][k])
                < 1e-6f);
      const auto op = present (bind_operation (p));
      for (auto region :
           { output_area{ 85, 74, 11, 7 }, output_area{ 5, 3, 1, 1 },
             output_area{ 178, 151, 4, 3 } })
        {
          const auto halo
              = op.needs ({ tag<space::input> (frame), 1, &facts }, region);
          _check (halo != tag<space::input> (frame));
          _compare (whole, run (input.crop (halo), p), region, 1e-6f);
        }
    }
  if (!fuji)
    _stack (facts, input);
  else
    for (const auto tiny :
         { pixel_rect{ 5, 3, 5, 100 }, pixel_rect{ 5, 3, 100, 5 } })
      _compare (input, run (input.crop (tiny), {}), tiny);
  auto flat = image_buffer::allocate (frame, sensor, { .scale = .5 });
  for (int y = frame.y; y < frame.y + frame.height; ++y)
    for (int x = frame.x; x < frame.x + frame.width; ++x)
      {
        const int color
            = fuji ? cases::fuji[(y % 6) * 6 + x % 6] : facts.cfa.at (x, y);
        flat (x, y) = .25f * (color + 1);
      }
  if (fuji)
    {
      auto constant = image_buffer::allocate (frame, sensor);
      for (int y = 3; y < 14; ++y)
        for (int x = 5; x < 16; ++x)
          constant (x, y) = .25f;
      for (int y = 3; y < 9; ++y)
        for (int x = 5; x < 11; ++x)
          {
            const pixel_rect period{ x, y, 6, 6 };
            _compare (constant, run (constant.crop (period), {}), period);
          }
    }
  // the reference side-column fallback can take a different color
  _compare (flat, run (flat, { .threshold = 1 }),
            fuji ? pixel_rect{ 37, 3, 113, 151 } : frame, 1e-6f);
}

int
main (int argc, char **argv)
{
  const auto target = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  _sensor (target, false);
  _sensor (target, true);
  _check (operation ("rawdenoise").presets.empty ());
  rawdenoise_settings p;
  p.bands[0][1] = 2.01f;
  _check (!valid_operation (p));
  _check (!valid_operation (rawdenoise_settings{ .threshold = -.01f }));
  const auto curve
      = rawdenoise_adjust (rawdenoise_settings::neutral, .5, 1, .25);
  _check (curve[2] == 1 && curve[1] == curve[3]
          && std::abs (curve[1] - (.5 + .5 / std::numbers::e)) < 1e-7);
  _check (rawdenoise_curve (curve, .5) == 1);
}
