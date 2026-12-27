/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "fixture.h"
#include "ir/edit_codec.h"
#include "ops/demosaic/settings.h"
#include "ops/denoiseprofile/settings.h"
#include "ops/exposure/edit.h"
#include "ops/highlights/settings.h"
#include "ops/hotpixels/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/analysis.h"
#include "runtime/cache.h"
#include "runtime/photo.h"
#include "runtime/tiles.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <algorithm>
#include <cmath>
#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    throw std::runtime_error ("raw controls failed at line "
                              + std::to_string (at.line ()));
}

static void
_dynamic_range (const std::filesystem::path &path)
{
  const auto source = present (pinned_source::read (path));
  auto data = std::vector (source.bytes ().begin (), source.bytes ().end ());
  // Fujifilm DevelopmentDynamicRange, one little-endian SHORT, DR100
  constexpr std::array<std::uint8_t, 12> tag{ 3, 20, 3, 0, 1, 0, 0, 0, 100 };
  auto entry = std::ranges::search (data, tag);
  _check (!entry.empty ());
  for (const int dr : { 100, 200, 400 })
    {
      entry[8] = std::uint8_t (dr);
      entry[9] = std::uint8_t (dr >> 8);
      const auto image = decode_source (pinned_source (data));
      const auto &facts = image.facts;
      const auto stops = dr == 400 ? 2 : dr == 200 ? 1 : 0;
      _check (facts.highlight_bias == stops);
      _check (exposure_compensation ({}, camera_exposure (facts)) == stops);
      _check (ops::denoiseprofile_defaults (facts).compensate_hilite_pres
              == (dr > 100));
      _check (ops::select_noise (facts, true).iso == int (facts.iso) >> stops);
    }
}

static void
_highlights (const std::filesystem::path &path, int bits)
{
  using namespace dt::ops;
  for (float limit : { 1.f, .625f })
    {
      cases::write_sensor (
          path, { input_kind::bayer, bits, bits == 24 }, cases::sensor_signal,
          [limit] (TIFF *t)
            {
              if (limit < 1)
                TIFFSetField (t, TIFFTAG_LINEARRESPONSELIMIT, double (limit));
            });
      const auto source = present (pinned_source::read (path));
      const auto original = decode_source (source);
      const auto &facts = original.facts;
      _check (facts.linear_response_limit == limit
              && facts.highlight_bias == 0);
      auto image = *initial_edit (original);
      auto &highlight = cases::step<highlights_settings> (image);
      _check (highlight.params.as<highlights_settings> ().clip == limit);
      constexpr sensor_levels gains{ 1.5f, 1, 2.f, 1 };
      cases::step<rawprepare_settings> (image).params
          = rawprepare_settings{ gains };
      revision_resources resources;
      resources.originals.emplace (source.id (), source);
      using enum highlight_method;
      for (auto method : { clip, lch, opposed })
        {
          cases::set (highlight.params, &highlights_settings::mode, method);
          const auto request
              = capture_request (cases::valid (image), resources,
                                 { photo_bounds (image, original) });
          const auto plan
              = prepare_render (request, [&] (const edit &)
                                  { return original_frame (original); });
          const auto &stage = plan.stages.back ();
          _check (stage.sensor_gains == gains);
          const auto rgb = std::ranges::find_if (
              stage.steps, [] (const prepared_step &step)
                { return step.output.model == color_model::rgb; });
          _check (rgb != stage.steps.end ());
          _check (
              rgb->saturation
              == (method == opposed ? gains : sensor_levels{ 2, 2, 2, 1 }));
        }
    }
}

static void
_flat_field (const std::filesystem::path &path, int bits)
{
  using namespace cases;
  for (const auto phases : { std::initializer_list<int>{ 0 },
                             { 3, 1, 0, 2 },
                             { 1, 2 },
                             { 0, 1, 3, 1 } })
    {
      write_sensor (
          path, { input_kind::bayer, bits, bits == 24, 6 }, [] (int, int)
            { return .25f; }, [phases] (TIFF *t) { flat_field (t, phases); });
      const auto source = present (pinned_source::read (path));
      const auto original = decode_source (source);
      auto p = initial_edit (original)
                   ->stack.front ()
                   .params.as<rawprepare_settings> ();
      const bool supported = phases.size () == 1 || *phases.begin () == 3;
      _check (bool (original.facts.pre_gain) == supported
              && !original.facts.post_gain);
      _check (p.flat_field == supported);
      p.borders = std::array{ 1, 2, 3, 4 };
      p.reference_gains = unbalanced;
      for (bool on : { false, true })
        {
          p.flat_field = on;
          const auto result = on_sensor (p, sensor_codes (original), original);
          _check (result.bounds () == pixel_rect{ 1, 2, 87, 77 });
          for (int x : { 20, 21 })
            for (int y : { 30, 31 })
              {
                const int phase
                    = phases.size () == 1 ? 0 : (x % 2) + 2 * (y % 2);
                const auto gain = 1. + phase + double (x) / sensor_width
                                  + 2. * y / sensor_height;
                _check (std::abs (result (x, y)
                                  - .25 * (on && supported ? gain : 1.))
                        < 2e-6);
              }
        }
    }
}

static void
_linear (const std::filesystem::path &path, int bits)
{
  using namespace cases;
  write_linear (path, bits);
  const auto source = present (pinned_source::read (path));
  const auto original = decode_source (source);
  _check (original.facts.kind () == input_kind::linear_raw
          && !original.facts.mosaic ());
  _check (original.facts.black == std::array{ 64.f, 128.f, 192.f, 128.f });
  _check (!camera_exposure (original.facts).automatic
          && original.facts.post_gain);
  auto image = *initial_edit (original);
  _check (
      std::ranges::none_of (image.stack, [] (const instance &i)
                              { return i.params.is<demosaic_settings> (); }));
  image.stack.resize (1);
  image.working = DT_COLORSPACE_LIN_REC709;
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  constexpr std::array gain{ 2.f, 1.f, 1.5f, 1.f };
  ops::raw_levels levels{ { 5, 10, 15, 10 }, 3072 };
  for (bool on : { false, true })
    {
      image.stack.front ().params
          = rawprepare_settings{ gain, levels, std::array{ 1, 2, 3, 4 }, on };
      const auto saved = decode_edit (encode_edit (valid (image)));
      const auto bounds = photo_bounds (*saved, original);
      _check (bounds == pixel_rect{ 0, 0, 77, 87 });
      const auto request = capture_request (saved, resources, { bounds });
      const auto full = evaluate_photo (request, original).pixels;
      const auto tiles
          = evaluate_tiled (request, original, memory_budget (16 << 20),
                            { 25, 20, true })
                .pixels;
      for (int x : { 0, 26, 76 })
        for (int y : { 0, 52, 86 })
          {
            const int u = 1 + y, v = 78 - x;
            const double correction = on ? 1. + (u + .5) / sensor_width
                                               + 2 * (v + .5) / sensor_height
                                         : 1.;
            for (int c = 0; c < 3; ++c)
              {
                const auto sample = 1000 + 3 * u + c + 2 * v;
                const auto expected = correction * gain[c]
                                      * (sample - levels.black[c])
                                      / (3072 - levels.black[c]);
                _check (std::abs (full (x, y, c) - expected) < 3e-5);
                _check (std::abs (tiles (x, y, c) - expected) < 3e-5);
              }
            _check (tiles (x, y, 3) == 1);
          }
    }
}

static void
_meter (const std::filesystem::path &path, bool floating)
{
  using namespace cases;
  write_sensor (path, { input_kind::bayer, floating ? 32 : 16, floating, 6 },
                [] (int x, int) { return x < 50 ? .25f : .5f; });
  const auto source = present (pinned_source::read (path));
  const auto original = decode_source (source);
  const auto facts = original.facts;
  const auto exposure = camera_exposure (facts);
  _check (bool (change_exposure ({}, exposure_field::deflicker, 1, exposure))
          != floating);
  const auto measured = analyze_raw (original);
  _check (measured.domain == facts.active
          && measured.black == (floating ? 5120 : 160));
  auto image = *initial_edit (original);
  image.stack
      = { step<rawprepare_settings> (image), step<demosaic_settings> (image),
          step<exposure_settings> (image) };
  image.stack.back ().params = exposure_settings{ .deflicker = true,
                                                  .percentile = 100,
                                                  .target = -2 };
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto request = [&]
    {
      return capture_request (decode_edit (encode_edit (valid (image))),
                              resources, { { 5, 6, 16, 14 } });
    };
  const auto before = request ();
  render_cache cache (memory_budget (4 << 20));
  _check (cache.publish (make_cache_key (*before, original),
                         evaluate_photo (before, original)));
  const auto edited
      = floating
            ? ops::raw_levels{ { .015625f, .03125f, .046875f, .0625f }, .75f }
            : ops::raw_levels{ { 101, 202, 303, 404 }, 3072 };
  image.stack.front ().params
      = rawprepare_settings{ unbalanced, edited, std::array{ 4, 2, 45, 3 } };
  const auto after = request ();
  _check (!cache.find (make_cache_key (*after, original)));
  const auto prepared = prepare_photo (after, original);
  const auto &stage = prepared.plan.stages.back ();
  const auto &hist = *stage.histogram;
  _check (hist.domain == pixel_rect{ 4, 2, 42, 78 });
  _check (hist.black == (floating ? 3413 : 253)
          && hist.white == (floating ? 65535 : 3072));
  const auto code = floating ? (.125 + .25 * .875) * 65535 / .75
                             : 256 + .25 * (4160 - 256);
  const auto ev
      = -2 - std::log2 ((code - hist.black) / (hist.white - hist.black));
  const auto actual
      = stage.steps.back ().op.settings.as<exposure_settings> ().measured;
  _check (actual && std::abs (*actual - ev) < .0001);
  _check (original.facts == facts
          && cache.find (make_cache_key (*before, original)));
}

static void
_monochrome (const std::filesystem::path &path, input_kind kind)
{
  using namespace cases;
  write_sensor (
      path, { kind, 16, false, 6 },
      [] (int x, int y)
        {
          const auto d = std::abs (x - 34) + std::abs (y - 36);
          return d == 0 ? 1.f : d == 1 ? .125f : .25f;
        },
      [kind] (TIFF *t)
        {
          if (kind == input_kind::xtrans)
            {
              constexpr std::array<std::uint16_t, 2> repeat{ 6, 6 };
              TIFFSetField (t, TIFFTAG_CFAREPEATPATTERNDIM, repeat.data ());
              TIFFSetField (t, TIFFTAG_CFAPATTERN, 36, fuji.data ());
            }
        });
  const auto source = present (pinned_source::read (path));
  const auto original = decode_source (source);
  auto image = *initial_edit (original);
  const bool physical = kind == input_kind::monochrome;
  auto p = rawprepare_settings{ .borders = std::array{ 2, 3, 4, 5 } };
  constexpr std::array gains{ 2.f, 1.f, 3.f, 1.f };
  if (!physical)
    p.reference_gains = gains;
  auto codes = sensor_codes (original);
  const auto normalized = on_sensor (p, codes, original);
  for (int y = 3; y < 9; ++y)
    for (int x = 2; x < 8; ++x)
      {
        const int site = kind == input_kind::xtrans
                             ? fuji[(y + 5) % 6 * 6 + (x + 3) % 6]
                             : 2 - x % 2 - y % 2;
        _check (normalized (x, y) == .25f * (physical ? 1.f : gains[site]));
      }
  const auto method = step<demosaic_settings> (image);
  image.stack = { { { 1 }, p },
                  { { 42 }, ops::hotpixels_settings{ .strength = 1 } },
                  method };
  _check (photo_bounds (image, original) == pixel_rect{ 0, 0, 75, 85 });
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto input
      = physical ? normalized
                 : on_sensor (rawprepare_settings{ unbalanced, {}, p.borders },
                              codes, original);
  for (const bool passthrough : { false, true, false })
    {
      image.stack.back () = method;
      if (passthrough)
        image.stack.back ().params
            = demosaic_settings{ reconstruction::monochrome };
      const auto request
          = capture_request (valid (image), resources, { { 0, 0, 75, 85 } });
      const auto prepared = plan (request, original);
      const auto &stage = prepared.stages.back ();
      const auto &hot = stage.steps.at (1);
      _check (hot.frame.monochrome == (physical || passthrough));
      const auto result = run_operation (
          input, hot.op, context_of (prepared, stage, hot, hot.change.bounds),
          backend::cpu, memory_budget (8 << 20));
      if (physical || passthrough)
        _check (result.pixels (34, 36) == .125f);
      else if (kind == input_kind::bayer)
        _check (result.pixels (34, 36) == .25f);
      _check (original.facts.kind () == kind);
    }
}

int
main (int argc, char **argv)
{
  cases::profile profile;
  if (argc == 2)
    _dynamic_range (argv[1]);
  else
    {
      const auto path = profile.home / "sensor.dng";
      _flat_field (path, 16);
      if (DT_TEST_CAMERA)
        {
          _flat_field (path, 24);
          _linear (path, 24);
        }
      for (bool floating : { false, true })
        {
          _meter (path, floating);
          _linear (path, floating ? 32 : 16);
        }
      for (auto kind :
           { input_kind::bayer, input_kind::xtrans, input_kind::monochrome })
        _monochrome (path, kind);
      _highlights (path, 16);
      if (DT_TEST_CAMERA)
        _highlights (path, 24);
    }
}
