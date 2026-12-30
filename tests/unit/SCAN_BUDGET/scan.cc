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
#include "ops/flip/settings.h"
#include "ops/toneequal/settings.h"
#include "runtime/dispatch.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <barrier>
#include <random>

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
constexpr pixel_rect frame{ 7, 11, 79, 53 };
constexpr instance_id light{ 1 }, scan{ 2 };
constexpr std::size_t rgba = 4 * sizeof (float) * frame.width * frame.height;
constexpr std::size_t residual
    = 3 * sizeof (float) * (frame.width + 2) * (frame.height + 1);

struct scene
{
  pinned_source source{ std::array<std::uint8_t, 1>{ 1 } };
  image_buffer input = image_buffer::allocate (
      frame, { color_model::rgb, channel_role::alpha });
  decoded_image original = cases::rgb_original (source.id (), input);
  revision_resources files{};
  edit photo = *initial_edit (original);

  scene ()
  {
    files.originals.emplace (source.id (), source);
    photo.output.type = photo.working;
    photo.stack = { { light, exposure_settings{} },
                    { scan, dither_settings{ dither_method::fs1_rgb } } };
    for (int y = 0; y < frame.height; ++y)
      for (int x = 0; x < frame.width; ++x)
        for (int c = 0; c < 4; ++c)
          input (frame.x + x, frame.y + y, c)
              = c == 3 ? float (x + y) / 256 : .5f;
  }

  request_ptr
  capture (render_options options) const
  {
    return capture_request (cases::valid (photo), files, options);
  }
};

void
_same (const image_buffer &got, const image_buffer &whole)
{
  const auto rect = got.bounds ();
  check (got.grid () == whole.grid () && got.format () == whole.format ());
  for (int y = rect.y; y < rect.y + rect.height; ++y)
    for (int x = rect.x; x < rect.x + rect.width; ++x)
      for (int c = 0; c < got.channels (); ++c)
        check (got (x, y, c) == whole (x, y, c));
}

void
_camera (const char *path)
{
  cases::profile profile;
  const auto source = pinned_source::read (path).value ();
  const auto original = decode_source (source);
  revision_resources files;
  files.originals.emplace (source.id (), source);
  auto photo = *initial_edit (original);
  photo.stack.push_back (
      { instance_id{ 100 }, dither_settings{ dither_method::fs1_gray } });
  render_options preview{};
  preview.grid.scale = 815. / photo_bounds (photo, original).width;
  preview.region = photo_bounds (photo, original, preview);
  preview.display = display_targets{ bind_target (photo.output) };
  const auto request = capture_request (cases::valid (photo), files, preview);
  render_dispatch engine;
  const auto image = engine.render (request, original);
  const auto control = evaluate_photo (request, original);
  check (image.pixels.bounds () == preview.region
         && image.output == control.output);
  _same (image.pixels, control.pixels);
}

void
_capacity (backend device)
{
  scene s;
  const auto request = s.capture ({ frame });
  // at the scan, the input, candidate and residual lattice must coexist
  constexpr auto host = 2 * rgba + residual;
  const bool gpu = device != backend::cpu;
  const memory_budget limit (gpu ? 2 * host : host);
  tile_stats stats;
  const tile_options policy{ 3, 3, false, &stats, device };
  {
    const auto image = evaluate_tiled (request, s.original, limit, policy);
    check (stats.whole_frame && stats.tiles == 1 && !stats.retry_code);
    check (stats.submitted > 1 && stats.device_tiles == std::size_t (gpu));
    check (limit.used () == rgba && limit.peak () == limit.capacity ());
    // a half step rounds down. the errors alternate the phase on each row
    for (int y = 0; y < frame.height; ++y)
      for (int x = 0; x < frame.width; ++x)
        {
          for (int c = 0; c < 3; ++c)
            check (image.pixels (frame.x + x, frame.y + y, c)
                   == ((x + y) & 1));
          check (image.pixels (frame.x + x, frame.y + y, 3)
                 == float (x + y) / 256);
        }
    const pixel_rect corner{ frame.x + frame.width - 1,
                             frame.y + frame.height - 1, 1, 1 };
    const auto part
        = evaluate_tiled (s.capture ({ corner }), s.original,
                          memory_budget (limit.capacity ()), policy);
    check (part.pixels.bounds () == corner && stats.tiles == 1
           && !stats.retry_code);
    _same (part.pixels, image.pixels);
  }
  check (!limit.used ());
  // a larger allowance must not buy a band that crowds out assembly
  if (!gpu)
    for (std::size_t size = host; size < 8 * rgba; size += rgba / 4)
      evaluate_tiled (request, s.original, memory_budget (size), { 512, 512 });
  const memory_budget small (host - 1);
  try
    {
      evaluate_tiled (request, s.original, small, policy);
      check (false);
    }
  catch (const std::bad_alloc &)
    {
      check (!small.used ());
    }
  render_dispatch dispatch (
      { .device = device, .edge = 3, .work_bytes = host });
  for (int i = 0; i < 2; ++i)
    {
      render_stats report;
      const auto result = dispatch.render (request, s.original, {}, &report);
      check (report.reused == (!gpu && i == 1));
      check (report.tiles.retry_code
             == (gpu ? halide_error_code_out_of_memory : 0));
      check (result.pixels (frame.x, frame.y) == 0);
    }
  s.photo.stack.back ().params = dither_settings{ dither_method::posterize3 };
  render_stats report;
  const auto changed
      = dispatch.render (s.capture ({ frame }), s.original, {}, &report);
  check (!report.reused && !report.tiles.whole_frame
         && changed.pixels (frame.x, frame.y) == .5f);
  // even one transposed row needs the complete clipped input
  s.photo.color.gamut = color_gamut::rec709;
  s.photo.stack.front ().params = flip_settings{ orientation::right };
  s.photo.stack.back ().params = dither_settings{ dither_method::fs1_rgb };
  const auto rotated = s.capture ({ { 1, 3, 15, 11 } });
  const auto fallback = evaluate_tiled (
      rotated, s.original, memory_budget (6 * rgba + residual), policy);
  check (stats.retry_code == (gpu ? halide_error_code_out_of_memory : 0)
         && !stats.device_tiles);
  _same (fallback.pixels, evaluate_photo (rotated, s.original).pixels);
}

void
_mask_storage ()
{
  scene s;
  auto pixels = image_buffer::allocate (
      frame, { color_model::none, channel_role::coverage });
  for (int y = frame.y; y < frame.y + frame.height; ++y)
    for (int x = frame.x; x < frame.x + frame.width; ++x)
      pixels (x, y) = .5f;
  const auto data = encode_raster (pixels);
  s.files.assets.emplace (data.id (), data);
  const mask_id group{ 99 };
  mask_group masks;
  for (int i = 1; i <= 24; ++i)
    {
      const mask_id id{ i };
      s.photo.masks.emplace (id, mask{ scan, data.id () });
      masks.members.push_back ({ id, DT_MASKS_COMBINE_MAXIMUM });
    }
  s.photo.masks.emplace (group, mask{ scan, masks });
  s.photo.stack.back ().coverage = group;
  const auto denied = [&] (std::size_t minimum)
    {
      const memory_budget too_small (minimum - 1);
      try
        {
          evaluate_tiled (s.capture ({ frame }), s.original, too_small,
                          { 3, 3 });
          check (false);
        }
      catch (const std::bad_alloc &)
        {
          check (!too_small.used ());
        }
    };
  denied (masks.members.size () * rgba / 4);
  stroke path;
  for (int i = 0; i < 8192; ++i)
    path.knots.push_back (
        { { float (i % 128) / 128, float (i / 128) / 64 }, .03f });
  s.photo.masks = { { group, mask{ scan, path } } };
  denied (path.knots.size ()
          * (sizeof (mask_knot) + 2 * sizeof (stroke_vertex)));
  auto both = parametric{ guide::input, mask_channel::lab_l };
  both.bands[1] = both.bands[0];
  s.photo.masks = { { group, mask{ scan, both } } };
  // the input, candidate, two Lab guides and decoded copies fit at once.
  // a completed scan must be able to release its input on the host
  for (const bool twice : { false, true })
    {
      if (twice)
        s.photo.stack.front ().params
            = dither_settings{ dither_method::fs1_rgb };
      const auto request = s.capture ({ { 13, 17, 21, 11 } });
      const auto part = evaluate_tiled (
          request, s.original, memory_budget (8 * rgba + residual), { 7, 5 });
      _same (part.pixels, evaluate_photo (request, s.original).pixels);
    }
}

image_buffer
_mosaic (pixel_rect full)
{
  auto raw = image_buffer::allocate (
      full, { color_model::none, channel_role::sensor });
  std::mt19937 random (153);
  for (int y = full.y; y < full.y + full.height; ++y)
    for (int x = full.x; x < full.x + full.width; ++x)
      raw (x, y) = float (random () % 65536) / 65536;
  return raw;
}

void
_rcd (backend device)
{
  constexpr pixel_rect full{ 3, 7, 1021, 527 };
  input_facts facts{ .decoder = image_decoder::bayer,
                     .full = full,
                     .active = full,
                     .cfa = { { 0, 1, 1, 2 } } };
  const auto raw = _mosaic (full);
  const auto op
      = present (bind_operation (demosaic_settings{ reconstruction::rcd }));
  const operation_frame sensor{ .bounds = tag<space::input> (full),
                                .facts = &facts,
                                .before_scan = true };
  for (int orientation : { 1, 6 })
    {
      facts.exif_orientation = orientation;
      const auto compare = [&] (output_area window)
        {
          const auto input = op.needs (sensor, window);
          const operation_context context{ .frame = sensor,
                                           .window = window,
                                           .working = default_working };
          const auto result
              = run_operation (raw.crop (input), op, context, device,
                               memory_budget (128 << 20));
          check (!result.stats.retry_code);
          return result.pixels;
        };
      const auto bounds = op.geometry (sensor).bounds;
      const output_area band{ 0, 156, bounds.width, 103 };
      check (op.needs (sensor, band) != sensor.bounds);
      _same (compare (band), compare (bounds));
    }
}

void
_guides ()
{
  // ordinary tiles and scan bands have identical guide rectangles here
  constexpr pixel_rect area{ 0, 0, 251, 1031 };
  const pinned_source source{ std::array<std::uint8_t, 1>{ 1 } };
  const input_facts facts{ .decoder = image_decoder::bayer,
                           .full = area,
                           .active = area,
                           .cfa = { { 0, 1, 1, 2 } },
                           .white = 1 };
  const decoded_image original{ source.id (), facts, _mosaic (area) };
  revision_resources files;
  files.originals.emplace (source.id (), source);
  toneequal_settings tone{ .bands = { .75f, -.875f, .6f, -.5f, .25f, -.5f,
                                      .75f, -.4f, .25f },
                           .details = toneequal_filter::none };
  edit photo{};
  photo.source = source.id ();
  photo.input = facts.traits ();
  photo.working = DT_COLORSPACE_LIN_REC709;
  photo.stack
      = { { instance_id{ 1 }, rawprepare_settings{ cases::unbalanced } },
          { instance_id{ 2 }, demosaic_settings{ reconstruction::rcd } },
          { instance_id{ 3 }, tone },
          { instance_id{ 4 }, dither_settings{} } };
  render_dispatch engine ({ .edge = area.width });
  const auto capture = [&]
    { return capture_request (cases::valid (photo), files, { area }); };
  engine.render (capture (), original);
  photo.stack.back ().params = dither_settings{ dither_method::fs8_rgb };
  const auto request = capture ();
  _same (engine.render (request, original).pixels,
         evaluate_photo (request, original).pixels);
  photo.stack.back ().params = dither_settings{ dither_method::fs16_rgb };
  const auto next = capture ();
  render_stats warm, cold;
  const auto reused = engine.render (next, original, {}, &warm);
  engine.clear ();
  const auto fresh = engine.render (next, original, {}, &cold);
  check (!warm.reused && warm.tiles.submitted < cold.tiles.submitted);
  _same (reused.pixels, fresh.pixels);
}

void
_contended ()
{
  scene s;
  const auto request = s.capture ({ frame });
  // enough for a scan, its caller's reservations and the other result
  const memory_budget pool (5 * rgba + residual);
  std::barrier start (2);
  work_queue queue (2);
  const auto render = [&] (std::stop_token stop)
    {
      bool first = true;
      return pool.evaluate (
          [&] (const memory_budget &work)
            {
              auto held = work.reserve (2 * rgba);
              if (std::exchange (first, false))
                start.arrive_and_wait ();
              return render_tiles (request, s.original, work, { 3, 3 }, stop);
            },
          stop);
    };
  {
    auto a = queue.submit (render);
    auto b = queue.submit (render);
    const auto x = a->get (), y = b->get ();
    _same (x.pixels, y.pixels);
    check (pool.used () == 2 * rgba && pool.peak () == pool.capacity ());
  }
  check (!pool.used ());
}

void
_mixed (backend device)
{
  scene s;
  for (int y = frame.y; y < frame.y + frame.height; ++y)
    for (int x = frame.x; x < frame.x + frame.width; ++x)
      for (int c = 0; c < 3; ++c)
        s.input (x, y, c) = float ((x * 31 + y * 37 + 17 * c) % 109 - 7) / 83;
  s.photo.color.gamut = color_gamut::rec709;
  s.photo.output.type = DT_COLORSPACE_SRGB;
  constexpr mask_id shared{ 3 };
  s.photo.stack
      = { { light, exposure_settings{ .125f }, true, shared },
          { instance_id{ 3 }, crop_settings{ .09f, .11f, .87f, .93f } },
          { instance_id{ 4 }, exposure_settings{}, false },
          { scan, dither_settings{ dither_method::fs1_gray }, true, shared },
          { instance_id{ 5 }, borders_settings{ .size = .1f } } };
  s.photo.masks.emplace (
      shared,
      mask{ light, threshold{ guide::candidate, channel::green, .3f }, .75f });
  const auto compare = [&] (render_options options)
    {
      const auto full = photo_bounds (s.photo, s.original, options);
      options.region = full;
      auto whole = prepare_photo (s.capture (options), s.original);
      whole.plan.device = device;
      const auto control = evaluate_photo (whole);
      check (!control.stats.retry_code);
      const auto &expected = control.pixels;
      options.region
          = { full.x + 2, full.y + 1, full.width - 3, full.height - 2 };
      tile_stats stats;
      const auto part = evaluate_tiled (s.capture (options), s.original,
                                        memory_budget (2 << 20),
                                        { 7, 5, false, &stats, device });
      check (stats.whole_frame && stats.tiles == 1 && !stats.retry_code);
      check (part.pixels.bounds () == options.region
             && part.output == expected.output);
      _same (part.pixels, expected.pixels);
      const auto plane = [&] (const auto &a, const auto &b)
        {
          check (a.has_value () == b.has_value ());
          if (a)
            _same (*a, *b);
        };
      plane (part.channel, expected.channel);
      plane (part.gamut, expected.gamut);
      plane (part.plane, expected.plane);
      check (part.masks.size () == expected.masks.size ());
      for (const auto &[id, mask] : part.masks)
        _same (mask, expected.masks.at (id));
    };
  render_options view{};
  view.grid = { .625, .125, -.25 };
  view.display = display_targets{ bind_target (s.photo.output) };
  view.gamut.emplace ();
  view.plane = shared;
  view.channel = channel_view{ light, guide::candidate, mask_channel::green };
  compare (view);
  cases::step<dither_settings> (s.photo).params = dither_settings{};
  render_options file{ .region = {},
                       .grid = { .75 },
                       .purpose = render_purpose::export_file,
                       .depth = precision::u8,
                       .all_masks = true };
  compare (file);
  file.resize_early = true;
  compare (file);
  s.photo.stack.back () = { instance_id{ 5 }, exposure_settings{ -.25f } };
  file.resize_early = false;
  compare (file);
}
}

int
main (int argc, char **argv)
{
  if (argc == 3 && std::string_view (argv[1]) == "camera")
    {
      _camera (argv[2]);
      return 0;
    }
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "opencl"
                          ? backend::opencl
                          : backend::vulkan;
  _capacity (device);
  _mixed (device);
  _rcd (device);
  if (device == backend::cpu)
    {
      _mask_storage ();
      _guides ();
      _contended ();
    }
}
