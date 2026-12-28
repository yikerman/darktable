/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/toneequal/settings.h"
#include "runtime/dispatch.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"

#include <chrono>
#include <latch>
#include <numeric>
#include <print>
#include <thread>

using namespace dt;
using namespace dt::ops;
using cases::check;
using cases::close;

namespace
{
constexpr instance_id tone{ 4 };
constexpr pixel_rect area{ 0, 0, 32, 16 };
constexpr std::size_t plane = area.width * area.height * sizeof (float);
constexpr float dark = .04f, light = .4f;

struct scene
{
  revision_resources files;
  edit image{};
  toneequal_settings settings{ .method = toneequal_method::value,
                               .details = toneequal_filter::none };
  render_options options{ .region = area, .readings = { tone } };
  image_buffer rgb = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha });
  decoded_image input{ {},
                       { .decoder = image_decoder::tiff,
                         .full = area,
                         .active = area,
                         .working = image.working },
                       rgb };

  explicit scene (std::uint8_t n = 1)
  {
    const pinned_source file (std::array{ n });
    files.originals.emplace (file.id (), file);
    input.source = image.source = file.id ();
    image.stack = { { tone, settings } };
    for (int y = 0; y < area.height; ++y)
      for (int x = 0; x < area.width; ++x)
        {
          const float value = x < 16 ? dark : light;
          rgb (x, y, 0) = value;
          rgb (x, y, 1) = value / 2;
          rgb (x, y, 2) = value / 4;
          rgb (x, y, 3) = .75f;
        }
  }

  evaluated_image
  render (render_dispatch &engine, render_stats &stats,
          std::stop_token stop = {})
  {
    image.stack.back ().params = settings;
    const auto request
        = capture_request (cases::valid (image), files, options);
    return engine.render (request, input, stop, &stats);
  }
};

const toneequal_reading &
_reading (const evaluated_image &result)
{
  return result.readings.at (tone).as<toneequal_reading> ();
}

void
_reuse (toneequal_filter filter, bool read)
{
  scene s;
  s.settings.details = filter;
  if (!read)
    s.options.readings.clear ();
  const execution_options policy{ .edge = 8 };
  render_dispatch engine (policy);
  render_stats cold, warm, fresh;
  const auto base = s.render (engine, cold);
  s.settings.bands[3] = 1;
  const auto changed = s.render (engine, warm);
  std::println ("filter {} reading {} submitted {} -> {}", int (filter), read,
                cold.tiles.submitted, warm.tiles.submitted);
  check (!warm.reused && warm.tiles.submitted < cold.tiles.submitted);
  check (cold.tiles.whole_frame == (filter != toneequal_filter::none));
  check (std::abs (changed.pixels (3, 7) - base.pixels (3, 7)) > 1e-4);
  render_dispatch other (policy);
  const auto expected = s.render (other, fresh);
  check (fresh.tiles.submitted == cold.tiles.submitted);
  for (int x = 0; x < area.width; ++x)
    for (int c = 0; c < 4; ++c)
      close (changed.pixels (x, 7, c), expected.pixels (x, 7, c), 1e-6);
  if (read)
    {
      const auto &a = _reading (base), &b = _reading (changed);
      check (a.histogram == b.histogram && a.spot && b.spot);
      close (*a.spot ({ 15, 8 }), *b.spot ({ 15, 8 }), 1e-6);
    }
  s.settings.smoothing = .5f;
  s.render (engine, fresh);
  check (!fresh.reused && fresh.tiles.submitted == warm.tiles.submitted);
  s.render (engine, fresh);
  check (fresh.reused);
}

void
_samples ()
{
  scene s;
  render_stats stats;
  render_dispatch engine ({ .edge = 8 });
  s.options.region = { 2, 2, 7, 4 };
  s.options.grid = { .5 };
  const auto result = s.render (engine, stats);
  const auto &r = _reading (result);
  // two half frames. extended log bins 171 and 277 map to 107 and 213
  check (r.histogram[107] == 256 && r.histogram[213] == 256);
  check (std::accumulate (r.histogram.begin (), r.histogram.end (), 0) == 512);
  close (r.low, std::log2 (dark), .01);
  close (r.high, std::log2 (light), .03);
  check (r.spot && !r.spot ({ -.51, 0 }) && !r.spot ({ 31.5, 5 }));
  close (*r.spot ({ -.5, 0 }), std::log2 (dark), 1e-6);
  close (*r.spot ({ 31, 15 }), std::log2 (light), 1e-6);
  // sum the three taps on the other side of the edge, toneequal.c:713-716
  constexpr double side = .124401914 + 2 * .076555024;
  close (*r.spot ({ 15.49, 7 }), std::log2 (dark + (light - dark) * side),
         1e-6);
  close (*r.spot ({ 15.5, 7 }), std::log2 (light + (dark - light) * side),
         1e-6);
  s.settings.exposure_boost = 1;
  const auto next = s.render (engine, stats);
  close (*_reading (next).spot ({ 0, 0 }), std::log2 (dark) + 1, 1e-6);
  close (*r.spot ({ 0, 0 }), std::log2 (dark), 1e-6);
}

void
_invalidate ()
{
  const auto misses = [] (auto change)
    {
      scene s;
      s.settings.details = toneequal_filter::guided;
      render_dispatch engine, reference;
      render_stats before, actual, cold;
      s.render (engine, before);
      change (s);
      const auto result = s.render (engine, actual);
      const auto expected = s.render (reference, cold);
      check (!actual.reused && actual.tiles.submitted == cold.tiles.submitted);
      close (result.pixels (3, 3), expected.pixels (3, 3), 1e-6);
    };
  misses ([] (scene &s) { s.settings.method = toneequal_method::mean; });
  misses ([] (scene &s) { s.settings.details = toneequal_filter::eigf; });
  misses ([] (scene &s) { ++s.settings.iterations; });
  misses ([] (scene &s) { s.settings.blending = 60; });
  misses ([] (scene &s) { s.settings.feathering = 12; });
  misses ([] (scene &s) { s.settings.quantization = .5f; });
  misses ([] (scene &s) { s.settings.exposure_boost = -1; });
  misses ([] (scene &s) { s.settings.contrast_boost = 1; });
  misses ([] (scene &s) { s.image.stack.back ().id = { 9 }; });
  misses (
      [] (scene &s)
        {
          s.image.working = s.input.facts.working = DT_COLORSPACE_LIN_REC709;
        });
  misses (
      [] (scene &s)
        {
          s.image.color.profile = s.input.facts.assigned.type
              = DT_COLORSPACE_SRGB;
        });
  misses (
      [] (scene &s)
        {
          s.options.grid = { .5 };
          s.options.region = { 0, 0, 16, 8 };
        });
  misses ([] (scene &s) { s.options.region = { 2, 1, 10, 8 }; });
  misses (
      [] (scene &s)
        {
          s.image.stack.insert (s.image.stack.begin (),
                                instance{ { 2 }, exposure_settings{ 1 } });
        });
  scene s;
  render_stats a, b;
  render_dispatch engine;
  s.image.stack.insert (s.image.stack.begin (),
                        instance{ { 2 }, crop_settings{ .right = .5f } });
  s.options.region = { 0, 0, 16, 16 };
  const auto left = s.render (engine, a);
  s.image.stack.front ().params = crop_settings{ .left = .5f };
  const auto right = s.render (engine, b);
  close (*_reading (left).spot ({ 0, 0 }), std::log2 (dark), 1e-6);
  close (*_reading (right).spot ({ 0, 0 }), std::log2 (light), 1e-6);
  scene other (2);
  other.image.stack = s.image.stack;
  other.options = s.options;
  other.render (engine, a);
  check (!a.reused && a.tiles.submitted == b.tiles.submitted);

  constexpr mask_id blend{ 1 };
  s.image.stack.front () = { { 2 }, exposure_settings{ 1 }, true, blend };
  s.image.masks.emplace (blend, mask{ { 2 }, 0.f });
  const auto unlit = s.render (engine, a);
  s.image.masks.at (blend).value = 1.f;
  const auto lit = s.render (engine, b);
  close (*_reading (lit).spot ({ 0, 0 }) - *_reading (unlit).spot ({ 0, 0 }),
         1, 1e-5);
}

void
_prefix ()
{
  scene s;
  s.settings.details = toneequal_filter::guided;
  render_dispatch engine;
  render_stats cold, warm;
  s.render (engine, cold);
  s.options.view = view_of<toneequal_settings> (tone, toneequal_view{ true });
  s.render (engine, warm);
  check (!warm.reused && warm.tiles.submitted < cold.tiles.submitted);
  s.options.view.reset ();
  constexpr instance_id first{ 11 };
  s.image.stack.insert (s.image.stack.begin (), instance{ first, s.settings });
  s.options.readings.insert (first);
  s.render (engine, cold);
  s.settings.bands[4] = 1;
  s.render (engine, warm);
  check (!warm.reused && warm.tiles.submitted + 4 == cold.tiles.submitted);
  s.image.stack.front ().params = s.settings;
  s.render (engine, warm);
  check (!warm.reused && warm.tiles.submitted + 2 == cold.tiles.submitted);
}

void
_replay ()
{
  scene s;
  s.settings.details = toneequal_filter::guided;
  s.image.stack.back ().params = s.settings;
  const auto request
      = capture_request (cases::valid (s.image), s.files, s.options);
  const memory_budget storage (plane), work (160 * 1024);
  render_cache cache (storage);
  // the device copy exceeds the budget, so the plan falls back before
  // opening any device
  const auto key = make_cache_key (*request, s.input, cache_stage::working,
                                   backend::vulkan);
  render_cache::guides guides{ cache, key, work, {} };
  const guide_lookup lookup = std::ref (guides);
  tile_stats stats{};
  {
    auto result = evaluate_tiled (
        request, s.input, work,
        { .stats = &stats, .device = backend::vulkan, .guides = &lookup });
    check (stats.retry_code == halide_error_code_out_of_memory
           && !stats.device_tiles);
    check (!storage.used () && !guides.cacheable);
    close (*_reading (result).spot ({ 0, 0 }), std::log2 (dark), 1e-5);
  }
  check (!work.used ());
  const auto cpu = make_cache_key (*request, s.input);
  {
    std::stop_source stop;
    render_cache::guides pending{ cache, cpu, work, stop.get_token () };
    const guide_lookup save = std::ref (pending);
    evaluate_tiled (request, s.input, work, { .guides = &save });
    check (storage.used () == plane);
    stop.request_stop ();
    try
      {
        pending.publish ();
        check (false);
      }
    catch (const job_canceled &)
      {
      }
  }
  check (!work.used () && !storage.used ());
}

void
_contention ()
{
  scene s;
  s.settings.details = toneequal_filter::guided;
  render_stats stats;
  render_dispatch single ({ .cache_bytes = 0 });
  s.render (single, stats);

  auto options = s.options;
  options.readings.clear ();
  options.through = tone;
  const auto request
      = capture_request (cases::valid (s.image), s.files, options);
  // the input reduction holds one RGBA image. one extra byte makes only
  // the final guide copy depend on memory another evaluation can free
  render_dispatch shared (
      { .work_bytes = single.peak () + 4 * plane, .cache_bytes = 0 });
  std::latch ready (1);
  std::jthread other (
      [&]
        {
          shared.analyze (request, s.input,
                          [&] (device_chain &, const image_buffer &,
                               const bound_operation &,
                               const operation_context &,
                               const memory_budget &work, std::stop_token)
                            {
                              const auto held = work.reserve (1);
                              ready.count_down ();
                              std::this_thread::sleep_for (
                                  std::chrono::milliseconds (100));
                              return typed_settings (true);
                            });
        });
  ready.wait ();
  const auto result = s.render (shared, stats);
  other.join ();
  close (*_reading (result).spot ({ 0, 0 }), std::log2 (dark), 1e-5);
  check (shared.used () == 5 * plane);
}

void
_work_only ()
{
  scene s;
  s.options.region = { 0, 0, 1, 1 };
  render_stats stats;
  // the cached pixel fits, but must not pin a work-budgeted report
  render_dispatch engine ({ .cache_bytes = plane - 1 });
  for (int i = 0; i < 2; ++i)
    {
      s.render (engine, stats);
      check (!stats.reused && !engine.used ());
    }
}

void
_budget (std::size_t capacity, toneequal_filter filter)
{
  scene s;
  s.settings.details = filter;
  render_dispatch engine (
      { .edge = 8, .work_bytes = 160 * 1024, .cache_bytes = capacity });
  render_stats stats;
  std::optional<toneequal_reading> saved;
  {
    const auto result = s.render (engine, stats);
    saved = _reading (result);
    check (bool (saved->spot));
    s.settings.bands[4] = .8f;
    const auto second = s.render (engine, stats);
    check (bool (_reading (second).spot));
    engine.clear ();
    check (engine.used () == (capacity >= plane ? 9 : 10) * plane);
  }
  check (engine.used () == plane);
  close (*saved->spot ({ 0, 0 }), std::log2 (dark), 1e-5);
  saved.reset ();
  check (!engine.used ());
  s.render (engine, stats);
  check (engine.used () == (capacity >= plane ? plane : 0));
  check (engine.peak () <= 160 * 1024 + capacity);
  engine.clear ();
  std::stop_source cancel;
  cancel.request_stop ();
  try
    {
      s.render (engine, stats, cancel.get_token ());
      check (false);
    }
  catch (const job_canceled &)
    {
    }
  check (!engine.used ());
}
}

int
main ()
{
  _samples ();
  _invalidate ();
  _prefix ();
  _replay ();
  _contention ();
  _work_only ();
  for (const auto filter : { toneequal_filter::none, toneequal_filter::guided,
                             toneequal_filter::eigf })
    {
      _reuse (filter, false);
      _reuse (filter, true);
      for (std::size_t capacity : { std::size_t (0), plane - 1, plane })
        _budget (capacity, filter);
    }
}
