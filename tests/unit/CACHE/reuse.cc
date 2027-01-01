/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/channelmixerrgb/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "ops/sigmoid/settings.h"
#include "runtime/cache.h"
#include "runtime/delivery.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <barrier>
#include <fstream>

using namespace dt;

static bool
_same (const image_buffer &a, const image_buffer &b)
{
  if (a.bounds () != b.bounds () || a.grid () != b.grid ()
      || a.format () != b.format ())
    return false;
  const auto r = a.bounds ();
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < a.channels (); ++c)
        if (a (x, y, c) != b (x, y, c))
          return false;
  return true;
}

int
main ()
{
  cases::profile paths;
  const auto chart = paths.home / "chart.tif";
  cases::write_chart (chart);
  const auto source = pinned_source::read (chart).value ();
  auto input
      = decode_source (source, decode_quality::full, DT_COLORSPACE_LIN_REC709);
  revision_resources available;
  available.originals.emplace (source.id (), source);
  const instance_id first{ 3 }, second{ 4 };
  const mask_id shared{ 8 };
  edit image = *initial_edit (input);
  image.stack = { { first, exposure_settings{ 1 }, true, shared },
                  { second, exposure_settings{ -1 }, true, shared } };
  image.masks.emplace (
      shared,
      mask{ first, threshold{ guide::candidate, channel::red, .5f }, .5f });
  render_options options{ input.rgb ().bounds () };
  options.plane = shared;
  options.measurements.push_back ({ measurement_kind::picker,
                                    measurement_space::working,
                                    { 0, 0, 1, 1 } });
  auto capture = [&]
    { return capture_request (cases::valid (image), available, options); };
  auto key = [&] { return make_cache_key (*capture (), input); };

  const auto a = capture ();
  const auto ka = key ();
  auto tagged = input;
  tagged.facts.cicp = DT_COLORSPACE_PQ_REC2020;
  if (make_cache_key (*a, tagged) == ka)
    return 40;
  auto pixels = evaluate_photo (a, input);
  constexpr std::size_t bytes = 5 * 3 * 5 * sizeof (float);
  memory_budget memory (2 * bytes);
  render_cache cache (memory);
  if (!cache.publish (ka, pixels) || memory.used () != bytes)
    return 1;
  auto held = cache.find (ka);
  if (!held || !held->observations.empty ())
    return 2;
  pixels.pixels (0, 0) = 12;
  if (held->pixels (0, 0) != cases::crossing.second[0]
      || held->plane.value () (0, 0) != .5f)
    return 3;

  const auto light = [&] (float ev)
    { cases::set (image.stack[1].params, &exposure_settings::ev, ev); };
  light (1);
  const auto kb = key ();
  if (cache.find (kb)
      || !cache.publish (kb, evaluate_photo (capture (), input)))
    return 4;
  light (-1);
  const auto cold = evaluate_photo (capture (), input);
  if (key () != ka || !_same (cache.find (key ())->pixels, cold.pixels)
      || !_same (*held->plane, *cold.plane))
    return 5;

  options.measurements.front ().region.x = 1;
  const auto moved = capture ();
  {
    const auto hit = cache.reuse (key (), *moved);
    const auto fresh = evaluate_photo (moved, input);
    if (!hit || !_same (hit->pixels, fresh.pixels)
        || std::get<picker_values> (hit->observations.at (0).values).mean
               != std::get<picker_values> (fresh.observations.at (0).values)
                      .mean
        || std::get<picker_values> (hit->observations.front ().values).mean[0]
               != cases::below.second[0])
      return 6;
  }
  options.measurements.front ().through = first;
  if (key () != ka || cache.reuse (key (), *capture ()))
    return 7;
  options.measurements.clear ();
  options.purpose = render_purpose::export_file;
  image.stack[0].name = "renamed";
  if (key () != ka
      || make_cache_key (*capture (), input, cache_stage::working,
                         backend::opencl)
             == ka
      || make_cache_key (*capture (), input, cache_stage::working,
                         backend::cpu, 2)
             == ka)
    return 8;
  // settings count even where they have no effect
  const auto unused = image.stack[0].params;
  cases::set (image.stack[0].params, &exposure_settings::percentile, 83);
  if (key () == ka)
    return 37;
  image.stack[0].params = unused;
  image.masks.at (shared).invert = true;
  if (key () == ka)
    return 9;
  image.masks.at (shared).invert = false;
  options.quality = render_quality::proxy;
  if (key () == ka)
    return 10;
  options.quality = render_quality::full;
  options.grid.offset_x = .25;
  if (key () == ka)
    return 11;
  options.grid = {};
  const auto defaults = capture ();
  options.filters.warp = pixel_filter::lanczos2;
  if (key () == ka || cache.find (key ()))
    return 42;
  options.filters = { .scaling = pixel_filter::bilinear };
  if (key () == ka || cache.find (key ())
      || defaults->options.filters.warp != pixel_filter::bicubic
      || defaults->options.filters.scaling != pixel_filter::lanczos3)
    return 43;
  options.filters = {};

  auto pin_b = cache.find (kb);
  light (2);
  const auto kc = key ();
  const auto c = evaluate_photo (capture (), input);
  if (cache.publish (kc, c) || memory.used () != 2 * bytes)
    return 12;
  pin_b.reset ();
  if (!cache.publish (kc, c) || cache.find (kb) || !cache.find (ka))
    return 13;
  cache.clear ();
  if (memory.used () != bytes || !_same (held->pixels, cold.pixels))
    return 14;
  held.reset ();
  if (memory.used () != 0)
    return 15;
  std::stop_source stop;
  stop.request_stop ();
  try
    {
      cache.publish (kc, c, stop.get_token ());
      return 16;
    }
  catch (const job_canceled &)
    {
    }
  if (cache.find (kc) || memory.used ())
    return 17;

  // profile replacement changes the delivery identically named on disk.
  // it enters the working stack only with an operation that uses the target.
  const auto path = paths.home / "print.icc";
  auto bind = [&] (dt_colorspaces_color_profile_type_t type)
    {
      const auto profile = linear_icc (type);
      std::ofstream (path, std::ios::binary)
          .write (reinterpret_cast<const char *> (profile.bytes ().data ()),
                  profile.bytes ().size ());
      const auto file = pinned_asset::read (path).value ();
      return bind_target (
          { DT_COLORSPACE_FILE, "print.icc", DT_INTENT_PERCEPTUAL, 0, 203 },
          file);
    };
  auto one = bind (DT_COLORSPACE_LIN_REC709);
  auto two = bind (DT_COLORSPACE_LIN_REC2020);
  auto requested = [&] (const bound_target &target)
    {
      return capture_request (cases::valid (image), available, options,
                              target);
    };
  auto differs =
      [&] (const bound_target &lhs, const bound_target &rhs, cache_stage stage)
    {
      return make_cache_key (*requested (lhs), input, stage)
             != make_cache_key (*requested (rhs), input, stage);
    };
  if (differs (one, two, cache_stage::working)
      || !differs (one, two, cache_stage::encoded)
      || _same (encode_frame (make_frame (*requested (one), c)),
                encode_frame (make_frame (*requested (two), c))))
    return 18;
  auto encoded = [&]
    { return make_cache_key (*requested (one), input, cache_stage::encoded); };
  const auto float_key = encoded ();
  try
    {
      cache.publish (float_key, c);
      return 19;
    }
  catch (const std::invalid_argument &)
    {
    }
  options.depth = precision::u8;
  const auto integer_key = encoded ();
  options.dithering = dither::automatic;
  if (float_key == integer_key || integer_key == encoded () || key () != kc)
    return 20;
  options.purpose = render_purpose::preview;
  options.display = display_targets{ one, {} };
  const auto display = [&]
    { return make_cache_key (*capture (), input, cache_stage::display); };
  const auto first_screen = display ();
  options.display->monitor = two;
  if (key () != kc || display () == first_screen)
    return 21;
  const auto photo = display ();
  options.show_mask = true;
  const auto mask_preview = display ();
  options.display->tones = window_encoding::srgb;
  if (key () != kc || display () == mask_preview)
    return 44;
  options.show_mask = false;
  if (display () != photo)
    return 45;
  options.gamut.emplace ();
  const auto managed = display ();
  options.display->tones = window_encoding::monitor;
  if (key () != kc || display () == managed)
    return 46;
  options.gamut.reset ();
  options.display.reset ();
  image.stack.push_back ({ instance_id{ 5 }, sigmoid_settings{} });
  auto high = bind_target (
      { DT_COLORSPACE_PQ_REC2020, "", DT_INTENT_PERCEPTUAL, 0, 1000 });
  if (!differs (one, high, cache_stage::working)
      || _same (evaluate_photo (requested (one), input).pixels,
                evaluate_photo (requested (high), input).pixels))
    return 22;
  // a change of a later operation leaves the pixels of the earlier ones valid
  options.through = second;
  if (differs (one, high, cache_stage::working) || key () != kc)
    return 23;
  cases::set (image.stack.back ().params, &sigmoid_settings::contrast, 2);
  if (key () != kc || !cache.publish (kc, c)
      || !cache.reuse (key (), *capture ()))
    return 42;
  cache.clear ();

  options = { input.rgb ().bounds () };
  image = *initial_edit (input);
  const revision_id nested{ 12 };
  image.stack = { { first, overlay_settings{ { nested, first } } } };
  edit layer = *initial_edit (input);
  layer.stack = { { first, exposure_settings{ 1 } },
                  { second, exposure_settings{ 2 } } };
  auto nested_key = [&]
    {
      available.revisions.insert_or_assign (nested, cases::valid (layer));
      return key ();
    };
  const auto kl = nested_key ();
  layer.stack.back ().params = exposure_settings{ 4 };
  if (kl != nested_key ())
    return 24;
  layer.stack.front ().params = exposure_settings{ 4 };
  if (kl == nested_key ())
    return 25;
  image.stack.front ().enabled = false;
  auto disabled = key ();
  layer.stack.clear ();
  image.stack.clear ();
  if (disabled != key ())
    return 26;

  const auto raw_path = paths.home / "sensor.dng";
  cases::write_bayer (raw_path);
  const auto raw_source = pinned_source::read (raw_path).value ();
  const auto raw = decode_source (raw_source);
  available.originals.emplace (raw.source, raw_source);
  image = *initial_edit (raw);
  cases::step<exposure_settings> (image).params
      = exposure_settings{ 0, 0, true, 40 };
  options = { photo_bounds (image, raw) };
  options.detail = true;
  auto raw_key = [&] { return make_cache_key (*capture (), raw); };
  const auto original = raw_key ();
  options.display = display_targets{ two };
  for (int mode : { 0, 1, 2 })
    {
      options.raw = raw_warning{ mode };
      const auto screen = [&]
        { return make_cache_key (*capture (), raw, cache_stage::display); };
      options.display->tones = window_encoding::monitor;
      const auto user = screen ();
      options.display->tones = window_encoding::srgb;
      if (raw_key () != original || (screen () == user) != (mode == 2))
        return 47;
    }
  options.raw.reset ();
  options.display.reset ();
  const auto raw_image = evaluate_photo (capture (), raw);
  if (!cache.publish (original, raw_image)
      || !_same (*cache.find (original)->detail, *raw_image.detail))
    return 27;
  auto other = raw;
  other.facts.active.width--;
  if (original == make_cache_key (*capture (), other))
    return 28;
  const auto saved = image.stack[0].params;
  image.stack[0].params = rawprepare_settings{ { { 1.25f, 1, 1, 1 } } };
  if (cache.find (raw_key ())
      || _same (raw_image.pixels, evaluate_photo (capture (), raw).pixels))
    return 29;
  image.stack[0].params = saved;
  if (!_same (cache.find (raw_key ())->pixels,
              evaluate_photo (capture (), raw).pixels))
    return 30;

  // two finishers for the same logical key, without pending entries or leaked
  // charges
  cache.clear ();
  std::barrier start (2);
  auto finish = [&]
    {
      start.arrive_and_wait ();
      cache.publish (original, raw_image);
    };
  std::jthread left (finish), right (finish);
  left.join ();
  right.join ();
  if (memory.used () != bytes || !cache.find (original))
    return 31;
  cache.clear ();
  if (memory.used () || memory.peak () > memory.capacity ())
    return 32;
  if (cache.publish (original, { raw_image.pixels, {} }))
    return 33;

  options = { { 1, 1, 2, 1 } };
  image = *initial_edit (input);
  image.stack.push_back (
      { first, exposure_settings{ .compensate_bias = true } });
  const auto manual = key ();
  auto &recorded = input.facts.camera_bias;
  recorded = 1;
  const auto compensated = key ();
  if (compensated == manual)
    return 34;
  const auto small = evaluate_photo (capture (), input);
  if (!cache.publish (compensated, small) || memory.used () != 32
      || !_same (cache.find (compensated)->pixels, small.pixels))
    return 35;
  options.measurements = {
    { measurement_kind::picker, measurement_space::working, { 0, 0, 1, 1 } }
  };
  if (cache.reuse (compensated, *capture ()))
    return 36;

  // a disabled candidate is still live when it feeds another instance's mask
  options = { input.rgb ().bounds () };
  image.stack = { { first, exposure_settings{ 1 }, false },
                  { second, exposure_settings{ -1 }, true, shared } };
  image.masks.emplace (
      shared, mask{ first, threshold{ guide::candidate, channel::red, .5f } });
  recorded = 0;
  const auto enabled = key ();
  const auto guided = evaluate_photo (capture (), input);
  image.stack.front ().params = exposure_settings{ -1 };
  if (key () == enabled
      || _same (guided.pixels, evaluate_photo (capture (), input).pixels))
    return 37;

  const pinned_asset mask_a (std::array<std::uint8_t, 1>{ 1 }),
      mask_b (std::array<std::uint8_t, 1>{ 2 });
  available.assets.emplace (mask_a.id (), mask_a);
  available.assets.emplace (mask_b.id (), mask_b);
  image.masks.at (shared).value = mask_a.id ();
  const auto raster = key ();
  image.masks.at (shared).value = mask_b.id ();
  if (raster == key ())
    return 38;
  // a disabled producer of a mask that never reads its settings
  const auto irrelevant = key ();
  image.stack.front ().params = exposure_settings{ 5 };
  if (irrelevant != key ())
    return 39;

  image = *initial_edit (input);
  const auto prior = key ();
  cases::write_chart (chart, 1, false);
  const auto changed = pinned_source::read (chart).value ();
  const auto replaced = decode_source (changed, decode_quality::full,
                                       DT_COLORSPACE_LIN_REC709);
  available.originals.emplace (changed.id (), changed);
  image = *initial_edit (replaced);
  if (make_cache_key (*capture (), replaced) == prior
      || _same (input.rgb (), replaced.rgb ()))
    return 40;
  try
    {
      make_cache_key (*capture (), input);
      return 41;
    }
  catch (const std::invalid_argument &)
    {
    }
}
