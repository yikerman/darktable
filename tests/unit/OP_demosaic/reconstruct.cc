/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/decoders/dng.h"
#include "codecs/input.h"
#include "fixtures.h"
#include "ir/edit_codec.h"
#include "ops/demosaic/settings.h"
#include "runtime/operation.h"
#include "runtime/tiles.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <cmath>
#include <cstdio>
#include <source_location>

using namespace dt;

static void
_check (bool value, std::source_location at = std::source_location::current ())
{
  if (!value)
    {
      std::fprintf (stderr, "failed line %u\n", at.line ());
      std::abort ();
    }
}

static void
_close (double actual, double expected, double eps = .00001,
        std::source_location at = std::source_location::current ())
{
  if (!(std::abs (actual - expected) <= eps))
    std::fprintf (stderr, "actual %g expected %g\n", actual, expected);
  _check (std::abs (actual - expected) <= eps, at);
}

static void
_same (const image_buffer &a, const image_buffer &b, float eps)
{
  const auto r = a.bounds ();
  _check (r == b.bounds () && a.grid () == b.grid ()
          && a.format () == b.format ());
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < 4; ++c)
        {
          if (!(std::abs (a (x, y, c) - b (x, y, c)) <= eps))
            std::fprintf (stderr, "mismatch x=%d y=%d c=%d\n", x, y, c);
          _close (a (x, y, c), b (x, y, c), eps);
          if (c == 3)
            _close (a (x, y, c), 1, 0);
        }
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "vulkan"
                          ? backend::vulkan
                          : backend::opencl;
  const memory_budget budget (512u << 20);
  // the complete sensor, upright in camera RGB
  auto run = [&] (const image_buffer &raw, input_facts facts,
                  demosaic_settings params, backend kind)
    {
      facts.exif_orientation = 1;
      auto op = present (bind_operation (params));
      const operation_frame frame{ tag<space::input> (facts.active), 1,
                                   &facts };
      const auto to = op.geometry (frame).bounds;
      const operation_context context{ .frame = frame,
                                       .window = to,
                                       .working = DT_COLORSPACE_LIN_REC709 };
      if (op.needs (frame, { 0, 0, 1, 1 }) == frame.bounds)
        op.settings = (*resolver_for ("demosaic")) (raw, op.settings, context);
      _check (!op.settings.as<demosaic_settings> ().measures (facts.kind ()));
      auto result = run_operation (raw, op, context, kind, budget);
      _check (result.stats.target == kind && result.stats.retry_code == 0);
      return result.pixels;
    };

  input_facts f{};
  f.decoder = image_decoder::bayer;
  f.active = f.full = { 3, 1, 33, 29 };
  for (const bayer_pattern cfa : { bayer_pattern{ { 0, 1, 1, 2 } },
                                   { { 1, 0, 2, 1 } },
                                   { { 1, 2, 0, 1 } },
                                   { { 2, 1, 1, 0 } } })
    {
      f.cfa = cfa;
      for (int sy : { 12, 13 })
        for (int sx : { 16, 17 })
          {
            auto raw = image_buffer::allocate (
                f.active, { color_model::none, channel_role::sensor });
            for (int y = 1; y < 30; ++y)
              for (int x = 3; x < 36; ++x)
                raw (x, y) = float (x == sx && y == sy);
            const auto ppg = run (raw, f, {}, device);
            _close (ppg (sx - 3, sy - 1, cfa.at (sx, sy)), 1);
            _close (ppg (sx - 3, sy - 1, 3), 1);
            _close (ppg (0, 0, 0), 0);
          }
    }

  for (bool xtrans : { false, true })
    {
      const auto path = paths.home / (xtrans ? "xtrans.dng" : "bayer.dng");
      cases::write_mosaic (path, xtrans);
      auto source = pinned_source::read (path).value ();
      auto decoded = decode_source (source);
      decoded.facts.iso = 800;
      edit image = *initial_edit (decoded);
      _check (xtrans == (image.input.kind == input_kind::xtrans));
      auto &settings = cases::step<demosaic_settings> (image).params;
      _check (settings.as<demosaic_settings> ().method
              == (xtrans ? reconstruction::markesteijn : reconstruction::rcd));
      const auto raw = cases::normalized (decoded);
      const auto &facts = decoded.facts;
      const auto balanced
          = cases::on_sensor (rawprepare_settings{ { { 2, 1, 3, 1 } } },
                              cases::sensor_codes (decoded), decoded, device);
      for (int y = 0; y < 6; ++y)
        for (int x = 0; x < 6; ++x)
          {
            const int c = xtrans ? cases::fuji[y * 6 + x] : (y & 1) + (x & 1);
            _close (balanced (x + 3, y + 1), raw (x + 3, y + 1)
                                                 * (c == 0   ? 2
                                                    : c == 1 ? 1
                                                             : 3));
          }
      revision_resources resources;
      resources.originals.emplace (image.source, source);
      const auto frame = photo_bounds (image, decoded);
      const auto render = [&]
        {
          return capture_request (cases::valid (image), resources, { frame });
        };
      const auto verify = [&] (const demosaic_settings &p)
        {
          std::fprintf (stderr, "method %u, green %u, sharpen %d\n",
                        unsigned (p.method), unsigned (p.greens), p.sharpen);
          settings = p;
          _check (*decode_edit (encode_edit (cases::valid (image))) == image);
          const auto expected = run (raw, facts, p, backend::cpu);
          _same (run (raw, facts, p, device), expected, .0004f);
          const auto request = render ();
          auto reference = evaluate_photo (request, decoded);
          tile_stats stats;
          const auto tiled = evaluate_tiled (
              request, decoded, budget, { 29, 27, false, &stats, device });
          _same (tiled.pixels, reference.pixels, .001f);
          // AMaZE looks further than this frame
          const bool far = p.method == reconstruction::amaze
                           || p.method == reconstruction::amaze_dual;
          _check (stats.whole_frame == far && stats.tiles == (far ? 1 : 9));
          if (!stats.whole_frame && device != backend::cpu)
            _check (stats.device_tiles == stats.tiles
                    && stats.retry_code == 0);
        };
      for (int index = 0; index <= int (reconstruction::photosites); ++index)
        {
          demosaic_settings p{ reconstruction (index) };
          if (!p.valid (image.input.kind))
            {
              settings = p;
              if (validate_order (image))
                return 2;
              continue;
            }
          verify (p);
        }
      if (!xtrans)
        {
          for (auto match :
               { green_match::local, green_match::full, green_match::both })
            verify ({ reconstruction::ppg, match, .07f, .2f, 2 });
          for (int i : { 0, 2, 3, 4 })
            verify ({ .method = reconstruction::lmmse, .refine = i });
        }
      else
        verify ({ .method = reconstruction::fdc, .fdc_iso = 400 });
      verify ({ .method
                = xtrans ? reconstruction::markesteijn : reconstruction::rcd,
                .sharpen = true,
                .sensitivity = 0,
                .boost = .2f,
                .center = .15f,
                .iterations = 2 });
      verify ({ .method = xtrans ? reconstruction::vng : reconstruction::ppg,
                .sharpen = true,
                .radius = 0.f,
                .iterations = 1 });
    }

  const auto path = paths.home / "gains.dng";
  cases::write_mosaic (path, false, true);
  const auto decoded = decode_source (pinned_source::read (path).value ());
  _check (decoded.facts.post_gain
          && decoded.facts.post_gain->values.size () == 4);
  const auto raw = cases::normalized (decoded);
  const auto gained = run (raw, decoded.facts, {}, device);
  const auto unchanged
      = run (raw, decoded.facts, { .gain_map = false }, device);
  for (const auto &[x, y] : { std::pair{ 0, 0 }, { 42, 40 }, { 86, 80 } })
    for (int c = 0; c < 3; ++c)
      _close (gained (x, y, c),
              unchanged (x, y, c) * (1 + (x + 3.5) / 91 + 2 * (y + 1.5) / 83));
  _close (gained (42, 40, 3), 1);
  f.active = f.full = { 3, 1, 1001, 1003 };
  auto large = image_buffer::allocate (
      f.active, { color_model::none, channel_role::sensor });
  for (int y = 1; y < 1004; ++y)
    for (int x = 3; x < 1004; ++x)
      large (x, y) = .25f;
  const auto sharp = run (
      large, f, { .sharpen = true, .radius = 0.f, .iterations = 1 }, device);
  for (int c = 0; c < 4; ++c)
    _close (sharp (500, 500, c), c == 3 ? 1 : .25f);
  // a floating sensor can hold what no radius or ratio follows from
  for (const float extreme :
       { 1e37f, 3e38f, std::numeric_limits<float>::infinity () })
    {
      large (300, 301) = extreme;
      const auto measured = run (large, f,
                                 { .greens = green_match::full,
                                   .sharpen = true,
                                   .radius = 0,
                                   .iterations = 1 },
                                 device);
      _check (std::isfinite (measured (900, 900, 1)));
    }
  // estimating radius and green ratio is global, but reconstructing a small
  // selection should not require full RGB storage for every iteration
  auto large_input = decoded;
  large_input.facts.post_gain.reset ();
  large_input.facts.full = { 0, 0, 1007, 1009 };
  large_input.facts.active = f.active;
  auto codes = sample_buffer<std::uint16_t>::allocate (
      large_input.facts.full, { color_model::none, channel_role::sensor });
  for (int y = 0; y < 1009; ++y)
    for (int x = 0; x < 1007; ++x)
      codes (x, y) = 1024;
  large_input.pixels = codes;
  edit edit = *initial_edit (large_input);
  auto &settings = cases::step<demosaic_settings> (edit).params;
  auto d = settings.as<demosaic_settings> ();
  d.sharpen = true;
  d.radius = 0;
  d.greens = green_match::both;
  d.iterations = 2;
  settings = d;
  revision_resources available;
  available.originals.emplace (edit.source, pinned_source::read (path));
  const auto request = capture_request (cases::valid (edit), available,
                                        { { 501, 503, 29, 31 } });
  tile_stats statistics;
  const auto cropped
      = evaluate_tiled (request, large_input, memory_budget (32 << 20),
                        { 16, 16, false, &statistics, device });
  _check (!statistics.whole_frame && statistics.tiles == 4
          && statistics.max_input_pixels < 110 * 110);
  _close (cropped.pixels (502, 504, 3), 1, 0);
  auto invalid = cases::post_gain (87, 81);
  invalid.pop_back ();
  try
    {
      read_post_gain (f, invalid, {});
      return 3;
    }
  catch (const std::invalid_argument &)
    {
    }
}
