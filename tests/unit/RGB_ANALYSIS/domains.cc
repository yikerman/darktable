/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/colorharmonizer/palette.h"
#include "ops/denoiseprofile/settings.h"
#include "ops/exposure/settings.h"
#include "ops/hazeremoval/settings.h"
#include "ops/rgbcurve/settings.h"
#include "ops/rgblevels/settings.h"
#include "ops/satcurvergb/settings.h"
#include "ops/tonecurve/settings.h"
#include "ops/toneequal/settings.h"
#include "runtime/dispatch.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include <numeric>

#include <cmath>
#include <future>
#include <print>

using namespace dt;
using namespace dt::ops;
using cases::check;
using cases::close;

static void
_compare (const picker_values &a, const picker_values &b)
{
  for (int c = 0; c < 3; ++c)
    {
      close (a.mean[c], b.mean[c], 1.e-6);
      close (a.minimum[c], b.minimum[c], 1.e-6);
      close (a.maximum[c], b.maximum[c], 1.e-6);
    }
}

static void
_photograph (std::string_view test, const char *path)
{
  const auto source = pinned_source::read (path).value ();
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  const auto decoded = decode_source (source);
  auto image = initial_edit (decoded);
  render_options options{ .region = {},
                          .purpose = render_purpose::export_file };
  if (test == "meter")
    {
      const auto id = cases::step<exposure_settings> (*image).id;
      options.through = id;
      options.region = photo_bounds (*image, decoded, options);
      options.measurements = { { measurement_kind::picker,
                                 measurement_space::working,
                                 { 710, 1200, 460, 436 },
                                 id,
                                 true } };
    }
  else
    {
      const operation_values params
          = test == "wavelets"
                ? operation_values (denoiseprofile_defaults (decoded.facts))
                : operation_values (hazeremoval_settings{ -.42f, .735f });
      image = checked (insert_default (*image, { { 100 }, params }));
      options.region = photo_bounds (*image, decoded, options);
    }
  const auto request = capture_request (image, resources, options);
  const memory_budget budget (execution_options{}.work_bytes);
  tile_stats stats;
  try
    {
      const auto result
          = evaluate_tiled (request, decoded, budget, { .stats = &stats });
      std::println ("{} {}x{} peak {} held {} tiles {} largest source tile {}",
                    test, options.region.width, options.region.height,
                    budget.peak (), budget.used (), stats.tiles,
                    stats.max_input_pixels);
      check (!stats.whole_frame);
      check (budget.used () == result.pixels.raw ()->size_in_bytes ());
      if (test == "meter")
        {
          const auto whole = evaluate_photo (request, decoded);
          const auto &values
              = std::get<picker_values> (result.observations.at (0).values);
          _compare (values, std::get<picker_values> (
                                whole.observations.at (0).values));
          auto upstream = *image;
          cases::step<exposure_settings> (upstream).enabled = false;
          const auto bare
              = capture_request (cases::valid (upstream), resources,
                                 { .region = options.region,
                                   .purpose = options.purpose,
                                   .through = options.through });
          const auto native = evaluate_photo (bare, decoded);
          const auto r = options.measurements.front ().region;
          for (int c = 0; c < 3; ++c)
            {
              double sum = 0;
              float low = native.pixels (r.x, r.y, c), high = low;
              for (int y = r.y; y < r.y + r.height; ++y)
                for (int x = r.x; x < r.x + r.width; ++x)
                  {
                    const auto v = native.pixels (x, y, c);
                    sum += v;
                    low = std::min (v, low);
                    high = std::max (v, high);
                  }
              close (values.mean[c], sum / (r.width * r.height), 2.e-6);
              close (values.minimum[c], low, 1.e-6);
              close (values.maximum[c], high, 1.e-6);
            }
          options.region = { 0, 0, 1, 1 };
          const memory_budget spot (256 << 20);
          const auto local = evaluate_tiled (
              capture_request (image, resources, options), decoded, spot);
          _compare (values, std::get<picker_values> (
                                local.observations.at (0).values));
          std::println ("native mean {} {} {}, spot peak {}", values.mean[0],
                        values.mean[1], values.mean[2], spot.peak ());
        }
      else
        check (std::isfinite (result.pixels (options.region.width / 2,
                                             options.region.height / 2)));
    }
  catch (const std::bad_alloc &)
    {
      std::println (stderr, "{} std::bad_alloc capacity {} peak {}", test,
                    budget.capacity (), budget.peak ());
      throw;
    }
  check (budget.used () == 0);
}

struct photograph
{
  pinned_source source;
  revision_resources files;
  image_buffer pixels;
  decoded_image original;
  edit image;

  explicit photograph (pixel_rect bounds, std::uint8_t key = 1)
      : source (std::array<std::uint8_t, 1>{ key }),
        pixels (image_buffer::allocate (
            bounds, { color_model::rgb, channel_role::alpha })),
        original{ source.id (),
                  { .decoder = image_decoder::tiff,
                    .full = bounds,
                    .active = bounds,
                    .working = DT_COLORSPACE_LIN_REC709 },
                  pixels },
        image (*initial_edit (original))
  {
    files.originals.emplace (source.id (), source);
    for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
      for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
        for (int c = 0; c < 4; ++c)
          pixels (x, y, c) = c == 3 ? .625f : 0.f;
  }

  request_ptr
  request (render_options options) const
  {
    return capture_request (cases::valid (image), files, std::move (options));
  }
};

static void
_samples ()
{
  constexpr pixel_rect bounds{ 0, 0, 1024, 768 };
  photograph p (bounds);
  p.pixels (382, 160, 0) = -16;
  p.pixels (0, 0, 1) = 256;
  p.pixels (1023, 767, 2) = 3;
  constexpr instance_id meter{ 5 }, disabled{ 6 };
  p.image.stack = { { meter, exposure_settings{ .ev = 1 } },
                    { disabled, exposure_settings{ .ev = 2 }, false } };
  constexpr pixel_rect spot{ 380, 160, 1, 1 }, corner{ 0, 0, 1, 1 };
  const measurement_request before{ .kind = measurement_kind::picker,
                                    .space = measurement_space::working,
                                    .region = spot,
                                    .through = meter,
                                    .before = true,
                                    .denoise = true };
  auto after = before;
  after.before = false;
  render_options options{ .region = { 900, 720, 1, 1 },
                          .through = disabled,
                          .measurements = { after,
                                            { measurement_kind::picker,
                                              measurement_space::working,
                                              corner,
                                              disabled,
                                              true,
                                              {},
                                              true },
                                            before,
                                            { measurement_kind::picker,
                                              measurement_space::input_rgb,
                                              spot, meter, true },
                                            { measurement_kind::range,
                                              measurement_space::working,
                                              { 1200, 300, 2, 1 },
                                              meter,
                                              true } } };
  const auto request = p.request (options);
  const memory_budget pool (128 << 10);
  tile_stats stats;
  const auto local
      = evaluate_tiled (request, p.original, pool, { 3, 2, false, &stats });
  check (!stats.whole_frame && local.observations.size () == 5);
  const auto pick = [&] (int i)
    { return std::get<picker_values> (local.observations.at (i).values); };
  // separable taps 1,4,6,4,1. the corner occurs with weight (1+4+6)^2
  close (pick (0).mean[0], -32. * 6 / 256, 0);
  close (pick (1).mean[1], 2. * 121, 0);
  close (pick (2).mean[0], -16. * 6 / 256, 0);
  close (pick (3).mean[0], 0, 0);
  check (!std::get<measured_range> (local.observations.at (4).values).limits);
  const auto full = evaluate_photo (request, p.original);
  for (int i = 0; i < 4; ++i)
    {
      check (local.observations[i].request == options.measurements[i]);
      _compare (pick (i),
                std::get<picker_values> (full.observations[i].values));
    }
  options.region = { 350, 240, 1, 1 };
  options.grid = { .5 };
  const auto zoomed = evaluate_tiled (p.request (options), p.original, pool);
  for (int i = 0; i < 4; ++i)
    {
      const auto &value = zoomed.observations.at (i);
      check (value.grid == sample_grid{});
      _compare (pick (i), std::get<picker_values> (value.values));
    }
  options.measurements.front ().space = measurement_space::lab;
  check (cases::refuses ([&] { p.request (options); }));
  options.measurements = {
    { measurement_kind::range, measurement_space::working, {}, meter, true }
  };
  const auto range = evaluate_tiled (p.request (options), p.original,
                                     memory_budget (32 << 20));
  check (std::get<measured_range> (range.observations.at (0).values).limits
         == std::pair{ 0.f, 256.f });
}

static photograph
_landscape (std::uint8_t key, float sky)
{
  constexpr pixel_rect bounds{ 0, 0, 321, 171 };
  photograph p (bounds, key);
  for (int y = 0; y < bounds.height; ++y)
    for (int x = 0; x < bounds.width; ++x)
      for (int c = 0; c < 3; ++c)
        p.pixels (x, y, c)
            = x >= 270 ? sky : .01f * (9 + (x * 3 + y * 7 + c) % 11);
  p.image.stack
      = { { { 1 }, exposure_settings{ .ev = -.5f } },
          { { 2 }, hazeremoval_settings{ .8f, .95f }, true, mask_id{ 1 } },
          { { 3 }, exposure_settings{ .ev = .5f } },
          { { 4 }, hazeremoval_settings{ -.42f, .735f } } };
  p.image.masks.emplace (mask_id{ 1 }, mask{ instance_id{ 2 }, .25f });
  return p;
}

static void
_compare (const image_buffer &part, const image_buffer &whole)
{
  const auto r = part.bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < 4; ++c)
        close (part (x, y, c), whole (x, y, c), 2.e-5);
}

static void
_domains ()
{
  const auto a = _landscape (1, .95f), b = _landscape (2, .48f);
  render_dispatch dispatcher;
  const auto check_domain = [&] (const photograph &p)
    {
      const auto whole
          = evaluate_photo (p.request ({ p.pixels.bounds () }), p.original);
      for (auto r :
           { pixel_rect{ 15, 16, 37, 19 }, pixel_rect{ 258, 88, 30, 41 } })
        {
          render_options options{ .region = r };
          const auto request = p.request (options);
          render_stats stats;
          const auto result
              = dispatcher.render (request, p.original, {}, &stats);
          check (!stats.reused && !stats.tiles.whole_frame);
          _compare (result.pixels, whole.pixels);
          dispatcher.render (request, p.original, {}, &stats);
          check (stats.reused);
          options.quality = render_quality::proxy;
          dispatcher.render (p.request (options), p.original, {}, &stats);
          check (!stats.reused);
          options.quality = render_quality::full;
          options.grid = { 2. };
          dispatcher.render (p.request (options), p.original, {}, &stats);
          check (!stats.reused);
        }
      return whole.pixels (20, 20);
    };
  auto first = std::async (std::launch::async, check_domain, std::cref (a));
  const auto second = check_domain (b);
  check (std::abs (first.get () - second) > .001f);

  const auto request = a.request ({ { 15, 16, 37, 19 } });
  const memory_budget small (1 << 20);
  try
    {
      evaluate_tiled (request, a.original, small);
      check (false);
    }
  catch (const std::bad_alloc &)
    {
      check (small.used () == 0 && small.peak () < 1024);
    }
  // a device copy of the analysis domain cannot fit. retry before any
  // allocation or submission reaches the selected device
  tile_stats fallback;
  const auto replay
      = evaluate_tiled (request, a.original, memory_budget (4 << 20),
                        { .stats = &fallback, .device = backend::opencl });
  check (fallback.retry_code == halide_error_code_out_of_memory
         && !fallback.device_tiles);
  _compare (replay.pixels, evaluate_photo (request, a.original).pixels);
  std::stop_source cancel;
  cancel.request_stop ();
  try
    {
      evaluate_tiled (request, a.original, small, {}, cancel.get_token ());
      check (false);
    }
  catch (const job_canceled &)
    {
      check (small.used () == 0);
    }
}

static void
_wavelets ()
{
  auto p = _landscape (1, .95f);
  for (auto mode : { denoise_color::rgb, denoise_color::yuv })
    {
      denoiseprofile_settings denoise{ .wavelet_color_mode = mode };
      denoise.bands[1][0] = 0;
      p.image.stack[1].params = denoise;
      p.image.stack.resize (3);
      const auto full
          = evaluate_photo (p.request ({ p.pixels.bounds () }), p.original);
      const memory_budget budget (8 << 20);
      for (auto r :
           { pixel_rect{ 0, 0, 27, 23 }, pixel_rect{ 121, 40, 43, 51 },
             pixel_rect{ 292, 144, 29, 27 } })
        {
          tile_stats stats;
          auto result = evaluate_tiled (p.request ({ r }), p.original, budget,
                                        { 16, 32, false, &stats });
          check (!stats.whole_frame && stats.tiles > 1);
          _compare (result.pixels, full.pixels);
        }
    }
}

static void
_reports ()
{
  constexpr instance_id levels{ 9 };
  render_options options{ .region = { 10, 10, 1, 1 }, .readings = { levels } };
  auto scene = _landscape (1, .95f);
  scene.image.stack.push_back ({ levels, rgblevels_settings{} });
  const auto request = scene.request (options);
  const auto full = evaluate_photo (request, scene.original);
  const auto measured
      = evaluate_tiled (request, scene.original, memory_budget (8 << 20));
  _compare (measured.pixels, full.pixels);
  const auto counts = [&] (const evaluated_image &result)
    { return result.readings.at (levels).as<scope_counts> (); };
  check (std::ranges::equal (counts (measured).values (),
                             counts (full).values ()));
  check (std::accumulate (counts (measured).values ().begin (),
                          counts (measured).values ().end (), 0)
         == 3 * 321 * 171);
}

static void
_panels ()
{
  auto p = _landscape (1, .9f);
  p.image.masks.clear ();
  p.image.stack
      = { { { 1 }, rgbcurve_settings{ .compensate_middle_grey = true } },
          { { 2 }, tonecurve_settings{} },
          { { 3 }, satcurvergb_settings{} },
          { { 4 }, colorharmonizer_settings{} },
          { { 5 }, toneequal_settings{ .details = toneequal_filter::none } } };
  const auto request
      = p.request ({ .region = { 2, 3, 3, 4 },
                     .measurements = { { measurement_kind::picker,
                                         measurement_space::lab,
                                         { 245, 32, 6, 5 },
                                         instance_id{ 2 },
                                         true } },
                     .readings = { { 1 }, { 2 }, { 3 }, { 4 }, { 5 } } });
  const auto whole = evaluate_photo (request, p.original);
  tile_stats stats;
  const auto small = evaluate_tiled (
      request, p.original, memory_budget (8 << 20), { .stats = &stats });
  check (!stats.whole_frame);
  _compare (std::get<picker_values> (whole.observations.at (0).values),
            std::get<picker_values> (small.observations.at (0).values));
  const auto &a = whole.readings, &b = small.readings;
  for (int i = 1; i <= 3; ++i)
    check (std::ranges::equal (a.at ({ i }).as<scope_counts> ().values (),
                               b.at ({ i }).as<scope_counts> ().values ()));
  check (a.at ({ 4 }).as<harmony_histogram> ()
         == b.at ({ 4 }).as<harmony_histogram> ());
  check (a.at ({ 5 }).as<toneequal_reading> ().histogram
         == b.at ({ 5 }).as<toneequal_reading> ().histogram);
}

static void
_ownership (bool serial)
{
  photograph p ({ 0, 0, 64, 64 });
  constexpr instance_id levels{ 9 };
  p.image.stack = { { levels, rgblevels_settings{} } };
  const auto request
      = p.request ({ .region = { 1, 1, 1, 1 }, .readings = { levels } });
  const auto key = make_cache_key (*request, p.original);
  constexpr auto sample = 4 * sizeof (float);
  constexpr auto histogram = scope_counts::bins * 4 * sizeof (std::uint32_t);
  const memory_budget work (8 << 20), storage (sample + histogram);
  render_cache cache (storage);
  std::optional<scope_counts> table, copy;
  {
    const auto result
        = evaluate_tiled (request, p.original, work, { .serial = serial });
    check (work.used () == sample + histogram);
    table = result.readings.at (levels).as<scope_counts> ();
    check (!render_cache (memory_budget (sample)).publish (key, result));
    check (cache.publish (key, result));
    copy = cache.find (key)->readings.at (levels).as<scope_counts> ();
    check (copy->counts != table->counts
           && std::ranges::equal (copy->values (), table->values ()));
    check (storage.used () == sample + histogram);
    for (const auto kind :
         { measurement_kind::picker, measurement_kind::histogram,
           measurement_kind::waveform })
      {
        auto sample_options = request->options;
        sample_options.measurements
            = { { kind, measurement_space::working, sample_options.region } };
        const auto hit = cache.reuse (key, *p.request (sample_options));
        check (hit.has_value () == (kind == measurement_kind::picker));
      }
  }
  cache.clear ();
  check (work.used () == histogram && storage.used () == histogram);
  table.reset ();
  check (work.used () == 0 && storage.used () == histogram);
  copy.reset ();
  check (storage.used () == 0);
}

int
main (int argc, char **argv)
{
  if (argc == 3)
    {
      _photograph (argv[1], argv[2]);
      return 0;
    }
  _reports ();
  _panels ();
  _ownership (false);
  _ownership (true);
  _samples ();
  _domains ();
  _wavelets ();
}
