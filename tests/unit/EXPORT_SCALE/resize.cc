/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/revision.h"
#include "codecs/input.h"
#include "codecs/render_assets.h"
#include "ops/borders/settings.h"
#include "ops/crop/settings.h"
#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "ops/hazeremoval/settings.h"
#include "ops/highlights/settings.h"
#include "ops/hotpixels/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rgblevels/settings.h"
#include "runtime/delivery.h"
#include "runtime/dispatch.h"
#include "session/jobs/export_batch.h"
#include "session/prepare_import.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "tests/unit/support/render.h"

#include <print>

using namespace dt;
using namespace dt::ops;
using cases::check, cases::close;

namespace
{
struct photograph
{
  pinned_source source{ std::array<std::uint8_t, 1>{ 1 } };
  revision_resources resources{};
  edit image{};
  image_buffer pixels;
  decoded_image original;
  photo_delivery delivery;

  explicit photograph (int width = 12, int height = 8)
      : pixels (image_buffer::allocate (
            { 0, 0, width, height },
            { color_model::rgb, channel_role::alpha })),
        original (cases::rgb_original (source.id (), pixels,
                                       DT_COLORSPACE_LIN_REC709))
  {
    image.source = source.id ();
    image.working = DT_COLORSPACE_LIN_REC709;
    resources.originals.emplace (source.id (), source);
    delivery.scale = .5;
    delivery.filters.scaling = pixel_filter::bilinear;
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
        for (int c = 0; c < 4; ++c)
          pixels (x, y, c) = c == 3 ? .375f : x % 2 ? .75f : .25f;
  }

  request_ptr
  capture () const
  {
    return capture_request (
        cases::valid (image), resources,
        delivery_options (delivery, image, original, color_model::rgb));
  }
};

void
_order ()
{
  photograph p;
  rgblevels_settings levels;
  levels.preserve = preserve_colors::none;
  levels.levels[0] = { .5f, .75f, 1.f };
  p.image.stack = { { { 1 }, levels } };
  auto early = p.capture ();
  p.delivery.high_quality = true;
  auto late = p.capture ();
  check (early->options.quality == render_quality::full);
  check (early->options.region == pixel_rect{ 0, 0, 6, 4 });
  render_dispatch dispatch ({ .edge = 1 });
  render_stats stats;
  const auto value = [&] (request_ptr r)
    {
      const auto result = dispatch.render (r, p.original, {}, &stats);
      check (!result.output);
      close (result.pixels (1, 1, 3), .375, 1e-6);
      return result.pixels (1, 1);
    };
  // an interior tent averages the stripes to .5. levels maps that to zero
  // while averaging their separately mapped values gives (0 + .5) / 2
  close (value (early), 0, 1e-6);
  close (value (late), .25, 1e-6);
  check (!stats.reused);
  close (value (early), 0, 1e-6);
  check (stats.reused);
  for (auto purpose : { render_purpose::preview, render_purpose::export_file })
    {
      render_options direct{ .region = { 0, 0, 6, 4 },
                             .grid = { .5 },
                             .purpose = purpose };
      direct.filters = p.delivery.filters;
      close (value (capture_request (cases::valid (p.image), p.resources,
                                     direct)),
             .25, 1e-6);
    }
  p.image.stack.push_back ({ { 2 }, borders_settings{ .size = .25f } });
  p.delivery.high_quality = false;
  const auto framed = p.capture ();
  const auto shown = dispatch.render (framed, p.original);
  check (shown.output && shown.pixels.bounds () == pixel_rect{ 0, 0, 8, 6 });
  close (shown.pixels (0, 0), 1, 1e-6);
  close (shown.pixels (3, 2), 0, 1e-6);
  p.delivery.upscale = true;
  for (double scale : { 1., 1.5 })
    {
      p.delivery.scale = scale;
      for (bool high : { true, false })
        {
          p.delivery.high_quality = high;
          const auto r = p.capture ();
          check (!r->options.resize_early);
          const auto stage = cases::plan (r, p.original).stages.back ();
          check (stage.steps.front ().frame.scale == 1
                 && stage.steps.back ().frame.scale == scale);
          check (dispatch.render (r, p.original).pixels.bounds ()
                 == pixel_rect{ 0, 0, int (16 * scale), int (12 * scale) });
        }
    }
}

void
_geometry ()
{
  photograph portrait (9, 10);
  portrait.image.stack = { { { 1 }, borders_settings{ .aspect = 2 } } };
  for (bool high : { true, false })
    {
      portrait.delivery.high_quality = high;
      auto r = portrait.capture ();
      check (r->options.region == pixel_rect{ 0, 0, 5, 10 });
      const auto result = evaluate_photo (r, portrait.original);
      check (result.pixels.bounds () == r->options.region);
      close (result.pixels (2, 1), 1, 1e-6);
      close (result.pixels (2, 5, 3), .375, 1e-6);
    }
  photograph p (6, 8);
  const mask_id id{ 3 };
  p.image.stack = { { { 1 }, crop_settings{ .left = .17f, .right = .76f } },
                    { { 2 }, flip_settings{ orientation::horizontal } },
                    { { 3 }, rgblevels_settings{}, true, id } };
  auto plane = image_buffer::allocate (
      { 0, 0, 4, 8 }, { color_model::none, channel_role::coverage });
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 4; ++x)
      plane (x, y) = x * .25f;
  const auto asset = encode_raster (plane);
  p.image.masks.emplace (id, mask{ { 3 }, asset.id () });
  p.resources.assets.emplace (asset.id (), asset);
  p.delivery.all_masks = true;
  for (bool edge : { false, true })
    {
      if (edge)
        p.image.stack.front ().params = crop_settings{ .left = 1.f / 3 };
      const auto r = p.capture ();
      const auto &o = r->options;
      check (o.region == pixel_rect{ 0, 0, 2, 4 });
      edit_projection view (p.image, { 1 }, original_frame (p.original), o);
      check (view.map.bounds == tag<space::shown> (o.region));
      check (view.reverse ({ 0, 0 }).x == 2);
      const auto result
          = evaluate_tiled (r, p.original, memory_budget (1 << 20), { 1, 1 });
      const auto &mask = result.masks.at (instance_id{ 3 });
      // at the edge the native and sampled crops remove two and one
      // columns. otherwise the sampled crop removes an extra native column
      close (mask (0, 1), (edge ? .625 : .125) / 4, 1e-6);
      close (mask (1, 1), (edge ? 2.375 : 1.5) / 4, 1e-6);
    }
}

void
_analysis ()
{
  photograph p (128, 96);
  p.image.stack = { { { 1 }, hazeremoval_settings{} } };
  const auto request = p.capture ();
  const auto whole = evaluate_photo (request, p.original);
  const auto tiled = evaluate_tiled (request, p.original,
                                     memory_budget (1 << 26), { 17, 13 });
  close (tiled.pixels (24, 15), whole.pixels (24, 15), 1e-5);
  p.image.stack.push_back (
      { { 2 }, overlay_settings{ { {}, instance_id{ 1 } } } });
  const auto overlay = evaluate_photo (p.capture (), p.original);
  check (overlay.pixels.bounds () == whole.pixels.bounds ());
}

void
_original (const cases::profile &paths, const std::filesystem::path &file,
           bool raw)
{
  catalog_store store (paths.database);
  edit_events events;
  const auto ids
      = import_photos (store, events, std::array{ prepare_import (file) });
  const auto document = load_revision (
      store, find_version (store, ids.front ())->head.value ());
  const auto &resources = document.resources;
  const auto &image = document.root;
  const auto decoded = decode_original (*image, resources);
  check (decoded.facts.raw () == raw);
  photo_delivery delivery;
  delivery.max_width = raw ? 977 : 2;
  delivery.depth = precision::u8;
  auto options
      = delivery_options (delivery, *image, decoded, color_model::rgb);
  check (options.region
         == (raw ? pixel_rect{ 0, 0, 977, 650 } : pixel_rect{ 0, 0, 2, 1 }));
  const auto req = capture_request (image, resources, options);
  const auto stage = cases::plan (req, decoded).stages.back ();
  for (const auto &step : stage.steps)
    check (step.frame.scale
           == (step.op.spec->formats (image->input.kind).reads == picture::rgb
                   ? options.grid.scale
                   : 1));
  render_dispatch engine;
  const auto out = engine.render (req, decoded);
  check (out.pixels.bounds () == options.region
         && std::isfinite (out.pixels (1, 0)));
  if (!raw)
    return;
  check (cases::refuses (
      [&]
        {
          engine.render (req, decode_source (req->original (),
                                             decode_quality::camera_preview));
        }));
  auto reconstructed = *image;
  reconstructed.stack.resize (first_rgb (reconstructed));
  const auto raw_only = cases::valid (reconstructed);
  check (first_rgb (reconstructed) == reconstructed.stack.size ()
         && raw_only.working_start () == reconstructed.stack.size ());
  const auto prefix = capture_request (raw_only, resources, options);
  check (engine.render (prefix, decoded).pixels.bounds () == options.region);
  delivery.high_quality = true;
  const auto hq = capture_request (
      image, resources,
      delivery_options (delivery, *image, decoded, color_model::rgb));
  const auto average
      = [&] (const render_request &request, const evaluated_image &result)
    {
      const auto encoded = deliver_pixels (request, result);
      const auto &pixels
          = std::get<sample_buffer<std::uint8_t>> (encoded.pixels);
      check (pixels.bounds () == options.region);
      std::uint64_t sum = 0;
      for (int y = 0; y < options.region.height; ++y)
        for (int x = 0; x < options.region.width; ++x)
          for (int c = 0; c < 3; ++c)
            sum += pixels (x, y, c);
      return double (sum) / (options.region.width * options.region.height * 3);
    };
  const auto early = average (*req, out);
  const auto late = average (*hq, engine.render (hq, decoded));
  std::println ("{}x{} mean 8-bit codes, default {} high quality {}",
                options.region.width, options.region.height, early, late);
  check (early != late);
  const instance_id sensor{ 501 };
  auto sensor_edit = checked (insert_default (
      *image, { sensor, hotpixels_settings{}, true, {}, .25f }));
  auto trial = *sensor_edit;
  const auto producer = cases::step<highlights_settings> (trial).id;
  const instance_id consumer{ 502 };
  const mask_id raster{ 88 };
  trial.masks.emplace (raster, mask{ producer, operation_raster{} });
  trial.stack.push_back ({ consumer, exposure_settings{}, true, raster, .5f });
  options.all_masks = true;
  const auto selected
      = capture_request (cases::valid (trial), resources, options);
  const auto rendered = engine.render (selected, decoded);
  const auto &masks = rendered.masks;
  check (masks.size () == 3 && masks.at (sensor).bounds () == options.region);
  close (masks.at (sensor) (40, 30), .25, 1e-6);
  for (int y = 0; y < options.region.height; y += 17)
    for (int x = 0; x < options.region.width; x += 13)
      close (masks.at (consumer) (x, y), masks.at (producer) (x, y) * .5,
             1e-6);
}
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  if (argc > 1)
    {
      const auto raw = paths.home / "mire1.cr2";
      std::filesystem::copy_file (argv[1], raw);
      _original (paths, raw, true);
      return 0;
    }
  const auto file = paths.home / "rgb.tif";
  cases::write_chart (file);
  _original (paths, file, false);
  auto settings = default_export ();
  check (!settings.delivery.high_quality);
  settings.delivery.high_quality = true;
  check (decode_export (encode_export (settings)).delivery.high_quality);
  _order ();
  _geometry ();
  _analysis ();
}
