/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/blurs/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/highlights/settings.h"
#include "ops/overlay/settings.h"
#include "ops/retouch/settings.h"
#include "runtime/tiles.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <cmath>
#include <cstdio>

using namespace dt;

static bool
_same (const image_buffer &a, const image_buffer &b)
{
  if (a.bounds () != b.bounds () || a.format () != b.format ()
      || a.grid () != b.grid ())
    return false;
  const auto r = a.bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        if (!(std::abs (a (x, y, c) - b (x, y, c)) < 5e-6f))
          {
            std::fprintf (stderr,
                          "sample at %d %d %d differs: %.9g and %.9g\n", x, y,
                          c, a (x, y, c), b (x, y, c));
            return false;
          }
  return true;
}

static bool
_same (const evaluated_image &a, const evaluated_image &b)
{
  if (bool (a.detail) != bool (b.detail) || bool (a.plane) != bool (b.plane))
    return false;
  return _same (a.pixels, b.pixels) && (!a.plane || _same (*a.plane, *b.plane))
         && (!a.detail || _same (*a.detail, *b.detail));
}

static bool
_too_small (const auto &run)
{
  try
    {
      run ();
    }
  catch (const std::bad_alloc &)
    {
      return true;
    }
  return false;
}

int
main ()
{
  const pinned_source source (std::array<std::uint8_t, 1>{ 1 });
  revision_resources available;
  available.originals.emplace (source.id (), source);
  constexpr pixel_rect frame{ 7, 13, 53, 41 };
  constexpr sample_format rgba{ color_model::rgb, channel_role::alpha };
  auto rgb = image_buffer::allocate (frame, rgba);
  for (int y = frame.y; y < frame.y + frame.height; ++y)
    for (int x = frame.x; x < frame.x + frame.width; ++x)
      {
        rgb (x, y, 0) = (x + y * 3) % 53 / 38.f;
        rgb (x, y, 1) = (x - y) / 49.f;
        rgb (x, y, 2) = (x % 7) - 3.f;
        rgb (x, y, 3) = .75f;
      }
  input_facts facts{};
  facts.full = facts.active = frame;
  facts.working = DT_COLORSPACE_LIN_REC709;
  facts.exif_orientation = 1;
  const decoded_image original{ source.id (), facts, rgb };
  edit image = *initial_edit (original);
  const instance_id producer{ 1 };
  const mask_id shared{ 1 };
  image.stack
      = { { producer, exposure_settings{ .25f }, true, shared },
          { instance_id{ 2 }, blurs_settings{ .legacy_radius = 2 } },
          { instance_id{ 3 }, defaults ("velvia") },
          { instance_id{ 4 }, defaults ("colorize") },
          { instance_id{ 5 }, exposure_settings{ -.25f }, true, shared } };
  image.masks.emplace (
      shared, mask{ producer,
                    threshold{ guide::candidate, channel::red, .75f }, .5f });
  const auto capture = [&] (render_options options)
    { return capture_request (cases::valid (image), available, options); };
  const memory_budget pool (16 << 20);
  render_options options{ frame };
  options.plane = shared;
  auto request = capture (options);
  const auto cold = evaluate_photo (request, original);
  tile_stats stats;
  {
    constexpr std::size_t retained
        = std::size_t (frame.width) * frame.height * 5 * sizeof (float);
    memory_budget small (retained + 17000);
    auto tiled = evaluate_tiled (request, original, small,
                                 { 128, 128, false, &stats });
    if (!_same (cold, tiled) || stats.tiles <= 1 || stats.whole_frame
        || stats.max_input_pixels >= frame.width * frame.height
        || small.used () != retained)
      return 1;
    if (!_too_small (
            [&]
              { evaluate_tiled (request, original, small, { 5, 3, true }); }))
      return 2;
    if (small.used () != retained || small.peak () > small.capacity ())
      return 3;
    auto serial
        = evaluate_tiled (request, original, pool, { 5, 3, true, &stats });
    if (!stats.whole_frame || stats.tiles != 1 || !_same (cold, serial))
      return 4;
  }

  // the second repair copies what the first has copied from far away
  const auto repair = [&] (pixel_rect to, pixel_rect from)
    {
      const float width = frame.width, height = frame.height;
      return ops::retouch_settings{
        { { .shape = ellipse{ { (to.x - frame.x + .5f) / width,
                                (to.y - frame.y + .5f) / height },
                              .06f,
                              .06f },
            .algorithm = ops::repair::clone,
            .source = { (from.x - to.x) / width, (from.y - to.y) / height } } }
      };
    };
  constexpr pixel_rect near{ 9, 15, 1, 1 }, middle{ 37, 30, 1, 1 },
      far{ 55, 51, 1, 1 };
  image.stack.push_back ({ instance_id{ 6 }, repair (middle, near) });
  image.stack.push_back ({ instance_id{ 7 }, repair (far, middle) });
  options.region = { 54, 48, 4, 5 };
  request = capture (options);
  const auto remote
      = evaluate_tiled (request, original, pool, { 2, 3, false, &stats });
  if (!_same (evaluate_photo (request, original), remote) || stats.tiles != 4
      || stats.max_input_pixels < 40 * 30)
    return 5;
  for (int c = 0; c < 3; ++c)
    if (std::abs (remote.pixels (far.x, far.y, c)
                  - cold.pixels (near.x, near.y, c))
        > 1e-5f)
      return 6;

  image.stack.resize (5);
  image.stack.insert (
      image.stack.begin () + 2,
      { instance_id{ 8 }, crop_settings{ .11f, .17f, .93f, .89f } });
  for (double scale : { .375, 1., 1.75 })
    {
      options.grid = { scale, .25, -.125 };
      options.region = photo_bounds (image, original, options);
      request = capture (options);
      const auto tiled
          = evaluate_tiled (request, original, pool, { 11, 7, false, &stats });
      if (!_same (evaluate_photo (request, original), tiled)
          || stats.tiles <= 1 || stats.whole_frame)
        return 7;
    }

  std::stop_source stop;
  stop.request_stop ();
  const auto used = pool.used ();
  try
    {
      evaluate_tiled (request, original, pool, {}, stop.get_token ());
      return 8;
    }
  catch (const job_canceled &)
    {
    }
  if (pool.used () != used)
    return 9;

  cases::profile paths;
  const auto file = paths.home / "test.dng";
  cases::write_bayer (file);
  const auto dng = pinned_source::read (file).value ();
  auto decoded = decode_source (dng);
  available.originals.emplace (decoded.source, dng);
  decoded.facts.full = { 0, 0, 36, 32 };
  decoded.facts.active = { 3, 1, 31, 27 };
  auto raw = sample_buffer<std::uint16_t>::allocate (
      decoded.facts.full, { color_model::none, channel_role::sensor });
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 36; ++x)
      raw (x, y) = 64 + ((113 * x + 7 * y + x * y) % 920);
  decoded.pixels = raw;
  image = *initial_edit (decoded);
  // isolate tile admission from whole-image highlight reconstruction
  cases::step<ops::highlights_settings> (image).enabled = false;
  cases::step<demosaic_settings> (image).params
      = demosaic_settings{ reconstruction::ppg };
  cases::step<exposure_settings> (image).params
      = exposure_settings{ 0, 0, true, 45, -3 };
  const auto base = image.stack.back ().id;
  image.stack.push_back (
      { instance_id{ base.value + 1 }, blurs_settings{ 4 } });
  options = {};
  options.detail = true;
  for (int orientation = 1; orientation <= 8; ++orientation)
    {
      decoded.facts.exif_orientation = orientation;
      options.region = photo_bounds (image, decoded);
      request = capture (options);
      const auto tiled
          = evaluate_tiled (request, decoded, pool, { 11, 9, false, &stats });
      if (!_same (evaluate_photo (request, decoded), tiled) || stats.tiles <= 1
          || stats.whole_frame || stats.max_input_pixels >= 31 * 27)
        return 10;
    }
  if (!_too_small (
          [&] { evaluate_tiled (request, decoded, memory_budget (32768)); }))
    return 11;
  const memory_budget exact (2 * 65536 * sizeof (std::uint32_t));
  if (!_same (evaluate_photo (request, decoded),
              evaluate_tiled (request, decoded, exact, { 7, 5 })))
    return 18;
  if (exact.peak () != exact.capacity () || exact.used ())
    return 19;

  options.measurements.push_back ({ measurement_kind::waveform,
                                    measurement_space::working,
                                    { 1, 1, 3, 3 } });
  request = capture (options);
  const memory_budget measured (4 << 20);
  {
    auto recorded
        = evaluate_tiled (request, decoded, measured, { 8, 8, false, &stats });
    const auto expected = evaluate_photo (request, decoded);
    if (!_same (recorded, expected) || !stats.whole_frame || stats.tiles != 1)
      return 12;
    auto readings
        = std::get<scope_counts> (recorded.observations.at (0).values);
    const auto &whole
        = std::get<scope_counts> (expected.observations.at (0).values);
    if (!std::ranges::equal (readings.values (), whole.values ()))
      return 13;
    const auto total = measured.used ();
    recorded.observations.clear ();
    if (measured.used () != total || readings.values ().size () != 3 * 4 * 256)
      return 14;
    readings.counts.reset ();
    if (measured.used () + 3 * 4096 != total)
      return 15;
  }
  if (measured.used ())
    return 16;
  image.stack.push_back ({ instance_id{ base.value + 2 },
                           overlay_settings{ { {}, base } },
                           true,
                           {},
                           .2f });
  options.measurements.clear ();
  request = capture (options);
  const auto layered
      = evaluate_tiled (request, decoded, pool, { 11, 9, false, &stats });
  if (!stats.whole_frame
      || !_same (layered, evaluate_photo (request, decoded)))
    return 17;

  // a secondary TIFF is decoded once and charged before any scene allocation
  const auto asset = paths.home / "layer.tif";
  cases::write_chart (asset);
  const auto layer = pinned_source::read (asset).value ();
  available.originals.emplace (layer.id (), layer);
  edit plain{};
  plain.source = layer.id ();
  const auto other = cases::valid (plain);
  available.revisions.emplace (revision_id{ 7 }, other);
  image = *initial_edit (original);
  image.stack.push_back (
      { instance_id{ 9 }, overlay_settings{ { revision_id{ 7 }, {} } } });
  request = capture ({ frame });
  const memory_budget denied (479);
  if (!_too_small ([&] { evaluate_tiled (request, original, denied); })
      || denied.peak ())
    return 20;
  const auto nested
      = evaluate_tiled (request, original, pool, { 5, 3, false, &stats });
  if (!stats.whole_frame
      || !_same (nested, evaluate_photo (request, original)))
    return 21;
  const memory_budget contested (125000);
  auto older = contested.reserve (105000);
  if (!_too_small ([&] { evaluate_tiled (request, original, contested); })
      || contested.used () != 105000)
    return 22;
}
