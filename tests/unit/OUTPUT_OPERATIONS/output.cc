/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "codecs/render_assets.h"
#include "ops/borders/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/dither/settings.h"
#include "ops/exposure/settings.h"
#include "ops/hotpixels/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/delivery.h"
#include "runtime/dispatch.h"
#include "session/edit_session.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/press.h"
#include "tests/unit/support/render.h"

#include <cmath>

using namespace dt;
using namespace dt::ops;
using cases::check, cases::close;

namespace
{
constexpr instance_id effect{ 3 }, other{ 4 }, last{ 5 };
constexpr pixel_rect area{ 0, 0, 9, 5 };
constexpr auto poster = dither_settings{ dither_method::posterize2 };
const auto linear = bind_target (
    { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });

struct photograph
{
  pinned_source source{ std::array<std::uint8_t, 1>{ 1 } };
  revision_resources resources{};
  edit image{};
  render_options options{ area };
  image_buffer input = image_buffer::allocate (
      area, { color_model::rgb, channel_role::alpha });
  decoded_image original
      = cases::rgb_original (source.id (), input, DT_COLORSPACE_LIN_REC709);

  photograph ()
  {
    resources.originals.emplace (source.id (), source);
    image.source = source.id ();
    image.working = DT_COLORSPACE_LIN_REC709;
    image.stack = { { effect, poster } };
    for (int y = 0; y < area.height; ++y)
      for (int x = 0; x < area.width; ++x)
        for (int c = 0; c < 4; ++c)
          input (x, y, c) = c == 3 ? .375f : .25f;
  }

  request_ptr
  capture (std::optional<bound_target> target = {}) const
  {
    return capture_request (cases::valid (image), resources, options, target);
  }

  image_buffer
  codes (std::optional<bound_target> target = {}) const
  {
    const auto request = capture (target);
    auto result
        = deliver_pixels (*request, evaluate_photo (request, original));
    return std::get<image_buffer> (result.pixels);
  }
};

void
_order ()
{
  photograph p;
  p.options.purpose = render_purpose::export_file;
  // a quarter in linear light is .53709873 in sRGB
  check (p.codes () (0, 0) == 1 && p.codes () (0, 0, 3) == .375f);
  check (p.codes (linear) (0, 0) == 0);
  auto &stack = p.image.stack;
  stack.push_back ({ other, exposure_settings{} });
  close (p.codes () (0, 0), 0, 1e-6);
  stack.back ().enabled = false;
  check (p.codes () (0, 0) == 1);
  stack.front ().enabled = false;
  close (p.codes () (0, 0), .53709873, 1e-6);
  stack.front ().enabled = true;
  stack.back ().enabled = true;
  edit_session history (cases::valid (p.image));
  const auto moved = move_instance (p.image, other, effect);
  check (moved.has_value ());
  check (history.apply (*moved) == edit_result::changed);
  p.image = *history.current ();
  check (p.codes () (0, 0) == 1);
  check (history.undo ());
  p.image = *history.current ();
  close (p.codes () (0, 0), 0, 1e-6);
  check (history.redo ());
  p.image = *history.current ();
  check (p.codes () (0, 0) == 1);
  p.options.through = other;
  const auto prefix = evaluate_photo (p.capture (), p.original);
  check (!prefix.output && prefix.pixels (0, 0) == .25f);
  p.options.through.reset ();
  p.image.stack.back ().params = dither_settings{ dither_method::posterize3 };
  check (p.codes () (0, 0) == .5f);
  p.image.stack.push_back ({ last, poster });
  check (p.codes () (0, 0) == 0);
}

void
_nested ()
{
  photograph p;
  p.options.purpose = render_purpose::export_file;
  p.options.depth = precision::u8;
  constexpr revision_id revision{ 7 };
  auto layer = p.image;
  p.image.stack = { { other, overlay_settings{ { revision } } } };
  const auto render = [&] (dither_settings settings)
    {
      layer.stack.front ().params = settings;
      p.resources.revisions.insert_or_assign (revision, cases::valid (layer));
      const auto result = evaluate_tiled (p.capture (), p.original,
                                          memory_budget (1 << 20), { 2, 2 });
      check (!result.output && result.pixels (0, 0, 3) == .375f);
      return result.pixels (0, 0);
    };
  // a nested edit is composited in working RGB before export quantization
  close (render (poster), .25 * (1 - .375), 1e-6);
  close (render ({}), .25, 1e-6);
}

prepared_photo
_deferred (render_purpose purpose)
{
  const pinned_source source{ std::array<std::uint8_t, 1>{ 2 } };
  revision_resources resources;
  resources.originals.emplace (source.id (), source);
  input_facts facts{};
  facts.decoder = image_decoder::monochrome;
  facts.full = facts.active = area;
  facts.white = 1;
  auto raw = image_buffer::allocate (
      area, { color_model::none, channel_role::sensor });
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      raw (x, y) = .25f;
  raw (4, 2) = 1;
  edit image{};
  image.source = source.id ();
  image.input = facts.traits ();
  image.working = DT_COLORSPACE_LIN_REC709;
  image.stack = { { instance_id{ 1 }, rawprepare_settings{} },
                  { instance_id{ 2 },
                    hotpixels_settings{ .strength = 1, .markfixed = true } },
                  { effect, demosaic_settings{ reconstruction::monochrome } },
                  { other, exposure_settings{ .deflicker = true,
                                              .percentile = 100,
                                              .target = -2 } },
                  { last, dither_settings{} } };
  return prepare_photo (
      capture_request (
          cases::valid (image), resources,
          { .region = area, .purpose = purpose, .depth = precision::u8 }),
      { source.id (), facts, raw });
}

void
_sensor ()
{
  // the original hot site sets the full-image meter to -2 EV. its marker
  // reaches the next site on screen only, before delivery and quantization
  const auto saved = _deferred (render_purpose::export_file);
  const auto preview = _deferred (render_purpose::preview);
  const auto screen = evaluate_photo (preview).pixels;
  close (screen.pixels (5, 2), .53709873, 1e-6);
  close (screen.pixels (4, 2), .27730418, 1e-6);
  const auto output = evaluate_photo (saved).pixels;
  check (saved.plan.stages.back ().histogram && output.output);
  close (output.pixels (0, 0), 71. / 255, 1e-7);
  check (output.pixels (5, 2) < .28f);
}

void
_readings ()
{
  photograph p;
  p.image.stack.front ().params = dither_settings{ dither_method::posterize3 };
  render_dispatch dispatch ({ .edge = 3 });
  const auto render = [&] (bool reused)
    {
      render_stats stats;
      const auto request = p.capture ();
      const auto image = dispatch.render (request, p.original, {}, &stats);
      check (stats.reused == reused);
      const auto frame = make_frame (*request, image);
      close (frame.pixels (0, 0), .21404114, 1e-6);
      close (frame.pixels (0, 0, 3), .375, 0);
      close (encode_frame (frame) (0, 0), .5, 1e-6);
      return frame;
    };
  render (false);
  render (true);
  p.options.measurements
      = { { measurement_kind::picker, measurement_space::delivery, area,
            effect, true },
          { measurement_kind::picker, measurement_space::delivery, area,
            effect },
          { measurement_kind::picker, measurement_space::working, area } };
  const auto mean = [] (const render_frame &frame, int index)
    {
      return std::get<picker_values> (frame.observations.at (index).values)
          .mean[0];
    };
  const auto measured = render (false);
  close (mean (measured, 0), .53709873, 1e-6);
  close (mean (measured, 1), .5, 1e-6);
  close (mean (measured, 2), .21404114, 1e-6);
  p.options.display = display_targets{ bind_target (p.image.output), linear };
  p.options.measurements.push_back (
      { measurement_kind::picker, measurement_space::proof, area });
  close (mean (render (false), 3), .21404114, 1e-6);
  p.options.measurements.clear ();
  p.options.display->monitor = linear;
  const auto request = p.capture ();
  render_stats stats;
  const auto image = dispatch.render (request, p.original, {}, &stats);
  check (stats.reused);
  const auto frame = make_frame (*request, image);
  close (encode_frame (frame) (0, 0), .21404114, 1e-6);
  check (cases::refuses ([&] { make_frame (*p.capture (linear), image); }));
  const auto other_profile
      = dispatch.render (p.capture (linear), p.original, {}, &stats);
  check (!stats.reused && other_profile.pixels (0, 0) == 0);
  p.options.channel = channel_view{ effect, guide::input, mask_channel::red };
  const auto probed = dispatch.render (p.capture (), p.original, {}, &stats);
  check (probed.channel && probed.pixels (0, 0) == image.pixels (0, 0));
  close ((*probed.channel) (0, 0), .53709873, 1e-6);
}

void
_grid ()
{
  photograph p;
  const mask_id shared{ 7 }, candidate{ 8 };
  p.image.stack = {
    { other, crop_settings{ .right = 8.f / 9, .bottom = .8f } },
    { effect, poster, true, shared },
    { last, borders_settings{ .size = 1.f / 3, .color = { .4f, .1f, .6f } } }
  };
  p.image.masks.emplace (shared, mask{ other, .5f });
  p.image.masks.emplace (
      candidate,
      mask{ effect, threshold{ guide::candidate, channel::red, .9f } });
  p.options.grid = { .5 };
  p.options.plane = candidate;
  p.options.region = photo_bounds (p.image, p.original, p.options);
  check (p.options.region == pixel_rect{ 0, 0, 6, 4 });
  const edit_projection placed (p.image, other, original_frame (p.original),
                                p.options);
  check (placed.forward (point_in<space::input>{ .5, .5 })
         == point_in<space::shown>{ 1, 1 });
  tile_stats stats;
  const auto result
      = evaluate_tiled (p.capture (), p.original, memory_budget (1 << 20),
                        { 2, 2, false, &stats });
  check (stats.tiles == 6 && !stats.whole_frame);
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 6; ++x)
      {
        const bool photo = x >= 1 && x <= 4 && y >= 1 && y <= 2;
        close (result.pixels (x, y), photo ? (.53709873 + 1) / 2 : .4, 1e-6);
        close (result.pixels (x, y, 3), photo ? .375 : 1, 1e-6);
        check ((*result.plane) (x, y) == float (photo));
      }
  auto plane = image_buffer::allocate (
      { 0, 0, 8, 4 }, { color_model::none, channel_role::coverage });
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 8; ++x)
      plane (x, y) = .75f;
  const auto asset = encode_raster (plane);
  p.resources.assets.emplace (asset.id (), asset);
  p.image.masks.at (candidate).value = asset.id ();
  const auto sampled = evaluate_tiled (p.capture (), p.original,
                                       memory_budget (1 << 20), { 2, 2 });
  close ((*sampled.plane) (1, 1), .75, 1e-6);
  check ((*sampled.plane) (0, 0) == 0);
  p.image.masks.at (candidate).value
      = threshold{ guide::candidate, channel::red, .9f };
  p.image.stack[1].enabled = false;
  const auto disabled = evaluate_photo (p.capture (), p.original);
  close (disabled.pixels (1, 1), .53709873, 1e-6);
  check ((*disabled.plane) (1, 1) == 1);
  p.options.format = { color_model::none, channel_role::coverage };
  const auto coverage = evaluate_photo (p.capture (), p.original);
  check (!coverage.output && coverage.pixels (1, 1) == 1
         && coverage.pixels (0, 0) == 0);
}

void
_interpolation ()
{
  photograph p;
  p.image.stack = { { other, exposure_settings{} } };
  const mask_id stripe{ 8 };
  p.image.masks.emplace (
      stripe, mask{ other, threshold{ guide::input, channel::red, .5f } });
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      {
        p.input (x, y) = float (x == 5);
        p.input (x, y, 1) = float (x);
      }
  p.options.purpose = render_purpose::export_file;
  p.options.plane = stripe;
  p.options.grid = { .5 };
  p.options.region = photo_bounds (p.image, p.original, p.options);
  const auto frozen = p.capture (linear);
  p.options.filters.scaling = pixel_filter::bilinear;
  const auto tent = p.codes (linear);
  close (tent (2, 1), .375, 1e-6);
  close (tent (2, 1, 1), 4.5, 1e-6);

  // the five nonzero taps at pixel 4 have weights 2, 5, 8, 5, 2
  p.options.grid = { .375, .5, .5 };
  p.options.region = photo_bounds (p.image, p.original, p.options);
  close (p.codes (linear) (1, 1), 5. / 22, 1e-6);

  // align sample 2 with source pixel 4 as in interpolation.c:934
  p.options.grid = { .5, -.5, -.5 };
  p.options.region = photo_bounds (p.image, p.original, p.options);
  for (const auto &[filter, weight] :
       { std::pair{ pixel_filter::bilinear, .25 },
         { pixel_filter::bicubic, .28125 },
         { pixel_filter::lanczos2, .2840301 },
         { pixel_filter::lanczos3, .3048325 } })
    {
      p.options.filters.scaling = filter;
      const auto request = p.capture (linear);
      const auto result = evaluate_tiled (request, p.original,
                                          memory_budget (1 << 20), { 1, 1 });
      close (result.pixels (2, 1), weight, 1e-6);
      close ((*result.plane) (2, 1), weight, 1e-6);
      close (result.pixels (2, 1, 1), 4, 1e-6);
      if (filter == pixel_filter::lanczos3)
        {
          close (result.pixels (1, 1), -.0677406, 1e-6);
          check ((*result.plane) (1, 1) == 0);
        }
    }
  p.options.grid = { .5 };
  p.options.region = frozen->options.region;
  const auto defaults = evaluate_photo (frozen, p.original);
  close (defaults.pixels (2, 1), p.codes (linear) (2, 1), 1e-6);
  check (defaults.pixels (2, 1) > tent (2, 1) + .05f);
  p.options.filters.warp = pixel_filter::lanczos3;
  check (cases::refuses ([&] { p.capture (); }));
}

void
_framed_raster ()
{
  photograph p;
  p.image.stack
      = { { other, borders_settings{ .size = 1.f / 3 } }, { effect, poster } };
  const auto full = photo_bounds (p.image, p.original, p.options);
  check (full == pixel_rect{ 0, 0, 14, 10 });
  auto plane = image_buffer::allocate (
      full, { color_model::none, channel_role::coverage });
  for (int y = 0; y < full.height; ++y)
    for (int x = 0; x < full.width; ++x)
      plane (x, y) = float (x + 2 * y) / 32;
  const auto asset = encode_raster (plane);
  p.resources.assets.emplace (asset.id (), asset);
  const mask_id id{ 8 };
  p.image.masks.emplace (id, mask{ effect, asset.id () });
  p.options.plane = id;
  p.options.grid = { .5 };
  p.options.filters.scaling = pixel_filter::bilinear;
  p.options.region = photo_bounds (p.image, p.original, p.options);
  check (p.options.region == pixel_rect{ 0, 0, 8, 6 });
  const auto sampled = evaluate_tiled (p.capture (), p.original,
                                       memory_budget (1 << 20), { 1, 1 });
  // three native pixels of padding become two. the tent at sample x
  // is centered at 2x - .5 with weights 1, 3, 3, 1 and repeated edges
  close ((*sampled.plane) (0, 0), (.125 + 2 * .125) / 32, 1e-7);
  close ((*sampled.plane) (2, 2), (3.5 + 2 * 3.5) / 32, 1e-7);
  close ((*sampled.plane) (7, 5), (12.875 + 2 * 8.875) / 32, 1e-7);
}

void
_scan ()
{
  photograph p;
  p.image.stack.front ().params = dither_settings{};
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      p.input (x, y) = .21303f + .0007f * x + .00017f * y;
  render_dispatch dispatch ({ .edge = 2 });
  p.options.depth = precision::u8;
  const auto run = [&] (bool whole, bool hit = false)
    {
      render_stats stats;
      const auto result
          = dispatch.render (p.capture (), p.original, {}, &stats);
      check (stats.reused == hit && stats.tiles.whole_frame == whole);
      return result.pixels;
    };
  const auto preview = run (false);
  p.options.purpose = render_purpose::thumbnail;
  close (run (false) (0, 0), preview (0, 0), 1e-7);
  p.options.purpose = render_purpose::export_file;
  const auto raster = run (true);
  const auto scan = p.capture ();
  const auto prepared = prepare_photo (scan, p.original);
  const auto &step = prepared.plan.stages.back ().steps.front ();
  check (step.needs_everything ());
  const auto count = std::size_t (area.width) * area.height;
  const auto scratch
      = 3 * sizeof (float) * (area.width + 2) * (area.height + 1);
  check (step.op.scratch (count, step.frame) == scratch);
  memory_budget budget (1 << 20);
  const auto evaluated = evaluate_tiled (scan, p.original, budget, { 2, 2 });
  const auto packed = std::get<sample_buffer<std::uint8_t>> (
      deliver_pixels (*scan, evaluated).pixels);
  try
    {
      evaluate_tiled (scan, p.original, memory_budget (budget.peak () - 1),
                      { 2, 2 });
      check (false);
    }
  catch (const std::bad_alloc &)
    {
    }
  // scatter the fractional remainder in 8-bit codes, in raster order
  std::array<std::array<double, 11>, 6> errors{};
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      {
        const double srgb = 1.055 * std::pow (p.input (x, y), 1. / 2.4) - .055;
        close (preview (x, y), srgb, 1e-6);
        const auto value = srgb * 255 + errors[y][x + 1];
        const auto code = std::round (value);
        close (raster (x, y), code / 255, 1e-7);
        check (packed (x, y) == code && packed (x, y, 3) == 96);
        check (raster (x, y, 3) == .375f);
        const auto e = (value - code) / 16;
        errors[y][x + 2] += 7 * e;
        errors[y + 1][x] += 3 * e;
        errors[y + 1][x + 1] += 5 * e;
        errors[y + 1][x + 2] += e;
      }
  p.options.dithering = dither::automatic;
  check (run (false, true) (0, 0) == raster (0, 0));
  p.options.region = { 2, 2, 7, 3 };
  const auto part = run (true);
  for (int y = 2; y < 5; ++y)
    for (int x = 2; x < 9; ++x)
      check (part (x, y) == raster (x, y));
  p.options.region = area;
  for (auto depth : { precision::u10, precision::u12, precision::u16,
                      precision::f16, precision::f32 })
    {
      p.options.depth = depth;
      const bool integer = !floating_point (depth);
      const auto result = run (integer);
      const auto steps = integer ? (1 << sample_bits (depth)) - 1 : 1;
      const double sample = preview (0, 0);
      close (result (0, 0),
             integer ? std::round (sample * steps) / steps : sample, 1e-7);
    }
  p.options.depth = precision::u8;
  p.options.grid = { .5 };
  p.options.region = photo_bounds (p.image, p.original, p.options);
  const auto scaled = run (true);
  for (int y = 0; y < 3; ++y)
    for (int x = 0; x < 5; ++x)
      close (scaled (x, y) * 255, std::round (scaled (x, y) * 255), 1e-6);
}

void
_profiles ()
{
  photograph p;
  const auto srgb = bind_target (
      { DT_COLORSPACE_FILE, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
      builtin_icc (DT_COLORSPACE_SRGB));
  p.image.stack.front ().params = dither_settings{ dither_method::posterize3 };
  check (p.codes (srgb) (0, 0) == .5f);
  const auto press = bind_target (
      { DT_COLORSPACE_FILE, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 },
      cases::press (true));
  p.options.display = display_targets{ linear, press, true };
  for (const auto &target : { srgb, bind_target (p.image.output), press })
    {
      const auto request = p.capture (target);
      const auto image = evaluate_photo (request, p.original);
      const auto frame = make_frame (*request, image);
      check (frame.pixels (0, 0, 3) == .375f);
    }
  p.options.display.reset ();
  p.options.purpose = render_purpose::export_file;
  p.options.depth = precision::u16;
  p.options.format = { color_model::cmyk, channel_role::ink };
  p.image.stack.front ().params = dither_settings{};
  const auto request = p.capture (press);
  tile_stats stats;
  const auto automatic = evaluate_tiled (
      request, p.original, memory_budget (1 << 20), { 2, 2, false, &stats });
  check (!stats.whole_frame);
  const auto separated = [&] (const evaluated_image &img)
    {
      return std::get<sample_buffer<std::uint16_t>> (
          deliver_pixels (*request, img).pixels);
    };
  const auto bypass = separated (automatic);
  const auto plain = separated ({ p.input, {} });
  for (int c = 0; c < 4; ++c)
    check (bypass (0, 0, c) == plain (0, 0, c));
  p.image.stack.front ().params = poster;
  const auto explicit_result = evaluate_photo (p.capture (press), p.original);
  const auto quantized = separated (explicit_result);
  auto black = image_buffer::allocate (area, p.input.format ());
  for (int y = 0; y < area.height; ++y)
    for (int x = 0; x < area.width; ++x)
      for (int c = 0; c < 4; ++c)
        black (x, y, c) = c == 3 ? .375f : 0.f;
  const auto expected = separated ({ black, {} });
  for (int c = 0; c < 4; ++c)
    check (explicit_result.pixels (0, 0, c) == (c == 3 ? .375f : 0.f)
           && quantized (0, 0, c) == expected (0, 0, c));
  check (quantized (0, 0, 3) != plain (0, 0, 3));
}
}

int
main ()
{
  _order ();
  _nested ();
  _sensor ();
  _readings ();
  _grid ();
  _interpolation ();
  _framed_raster ();
  _scan ();
  _profiles ();
}
