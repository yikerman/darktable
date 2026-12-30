/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/ashift/settings.h"
#include "ops/borders/settings.h"
#include "ops/crop/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "ops/flip/settings.h"
#include "ops/lens/settings.h"
#include "ops/liquify/settings.h"
#include "ops/overlay/settings.h"
#include "ops/rawprepare/settings.h"
#include "runtime/dispatch.h"
#include "tests/unit/FRAME_PROJECTION/frame.h"
#include "tests/unit/OP_crop/labels.h"

#include <print>

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
constexpr instance_id light{ 11 }, mirror{ 4 }, trim{ 7 }, glass{ 2 },
    border{ 9 };

void
_landmark (const edit_projection &view, point_in<space::input> p,
           point_in<space::shown> q,
           std::source_location at = std::source_location::current ())
{
  const auto shown = view.forward (p);
  const auto input = view.reverse (q);
  check (std::hypot (shown.x - q.x, shown.y - q.y) < 1e-5
             && std::hypot (input.x - p.x, input.y - p.y) < 1e-5,
         at);
}

std::shared_ptr<const frame_projection>
_path (const request_ptr &request, const decoded_image &photo,
       const memory_budget &budget = memory_budget (1 << 20))
{
  return prepare_projection (*request, photo, [&] (std::size_t bytes)
                               { return budget.reserve (bytes); });
}

void
_replacement (std::size_t cache, const memory_budget &budget)
{
  cases::labels photo (120, 80);
  auto image = photo.photo (
      { { light, exposure_settings{}, false },
        { mirror, flip_settings{ orientation::horizontal } },
        { trim, crop_settings{ .left = .25f, .right = .75f } } });
  const render_options options{ .region = { 0, 0, 30, 40 }, .grid = { .5 } };
  render_dispatch engine ({ .cache_bytes = cache });
  render_view view ({ 1 }, { 2 });
  const auto request = photo.request (image, options);
  const auto first = view.request (request);
  render_stats stats;
  const auto pixels = engine.render (request, photo.image, {}, &stats);
  // (5,10) samples (10.5,20.5), before the crop (40.5,20.5) and before
  // the mirror (78.5,20.5)
  check (!stats.reused && std::abs (pixels.pixels (5, 10) - 2129.5) < .01);
  check (view.accept (
      first, cases::preview_frame (*request, photo.image, pixels, budget)));
  const auto cost = budget.used ();
  check (cost > 0);
  const auto held = view.accepted ();
  const auto project = [] (const view_frame &v)
    {
      return project_instance (v.frame->projection, *v.request, light)
          .value ();
    };
  _landmark (project (*held), { 79, 20 }, { 4.75, 9.75 });
  std::ranges::rotate (image.stack, image.stack.begin () + 1);
  const auto replacement = photo.request (image, options);
  const auto stale = view.request (request);
  const auto current = view.request (replacement);
  check (view.accepted () == held && !view.current (first));
  const auto same = engine.render (replacement, photo.image, {}, &stats);
  check (stats.reused == bool (cache)
         && cases::same (same.pixels, pixels.pixels));
  check (view.accept (current, cases::preview_frame (*replacement, photo.image,
                                                     same, budget)));
  check (!view.accept (
      stale, cases::preview_frame (*request, photo.image, pixels, budget)));
  check (budget.used () == 2 * cost && budget.peak () == 3 * cost);
  const auto old = project (*held), next = project (*view.accepted ());
  check (old.bounds.width == 120 && next.bounds.width == 60);
  _landmark (old, { 79, 20 }, { 4.75, 9.75 });
  _landmark (next, { 10, 20 }, { 4.75, 9.75 });
  view.hide ();
  check (!view.accepted () && budget.used () == 2 * cost);
  _landmark (next, { 10, 20 }, { 4.75, 9.75 });
}

void
_lens ()
{
  cases::labels photo (120, 80);
  photo.image.facts.correction
      = dng_lens{ .warp = { { 1.25f }, { 1 }, { .75f } } };
  auto image
      = photo.photo ({ { light, exposure_settings{}, false },
                       { glass, lens_settings{ .method = lens_method::metadata,
                                               .scale_md = .7f } },
                       { trim, crop_settings{} } });
  render_dispatch engine;
  const render_options options{ .region = { 0, 0, 60, 40 },
                                .grid = { .5, .5, -.25 } };
  std::optional<edit_projection> retained;
  const memory_budget budget (8192);
  const auto original = photo.image.rgb ().lifetime ();
  std::weak_ptr<const render_request> prior;
  std::size_t cost = 0;
  for (const bool moved : { false, true })
    {
      const auto request = photo.request (image, options);
      if (!moved)
        prior = request;
      render_stats stats;
      const auto pixels = engine.render (request, photo.image, {}, &stats);
      check (stats.reused == moved);
      auto frame = make_frame (*request, pixels);
      frame.projection = _path (request, photo.image, budget);
      const auto item
          = project_instance (frame.projection, *request, light).value ();
      // green samples at 1 / (1.25 * .7) = 8/7 about (60,40)
      _landmark (item,
                 moved ? point_in<space::input>{ 74, 33 }
                       : point_in<space::input>{ 76, 32 },
                 { 36.5, 16.375 });
      if (!moved)
        {
          retained = item;
          cost = budget.used ();
          std::println ("retained lens, crop and grid {} bytes", cost);
          check (cost >= 16 * 6 * sizeof (float));
        }
      else
        check (budget.used () == 2 * cost);
      std::swap (image.stack[0], image.stack[1]);
    }
  photo.image = cases::labels (1, 1).image;
  check (original.expired () && prior.expired () && budget.used () == cost);
  _landmark (*retained, { 76, 32 }, { 36.5, 16.375 });
  retained.reset ();
  check (budget.used () == 0);
}

void
_insertion ()
{
  const cases::labels photo (120, 80);
  auto image = photo.photo ({ { light, exposure_settings{} },
                              { border, borders_settings{ .size = .2f } } });
  const instance dormant{ trim, crop_settings{}, false };
  const auto request = photo.request (image, { .region = {}, .grid = { .5 } });
  const auto path = _path (request, photo.image);
  check (!project_instance (path, *request, trim));
  const auto before
      = project_instance (path, *request, trim, &dormant).value ();
  const auto effect = project_instance (path, *request, border).value ();
  // a 20 percent border adds 30 native pixels or 15 samples. eight of
  // them precede the photograph on each axis
  check (before.bounds == input_area{ 0, 0, 120, 80 }
         && effect.bounds == input_area{ 0, 0, 60, 40 }
         && before.map.bounds == rect_in<space::shown>{ 0, 0, 75, 55 });
  _landmark (before, { 20, 10 }, { 17.75, 12.75 });
  _landmark (effect, { 10, 5 }, { 18, 13 });
  image.stack.insert (image.stack.begin () + 1, dormant);
  const auto explicit_slot = photo.request (image, request->options);
  _landmark (project_instance (_path (explicit_slot, photo.image),
                               *explicit_slot, trim)
                 .value (),
             { 20, 10 }, { 17.75, 12.75 });

  const auto partial = photo.request (
      image, { .region = {}, .grid = { .5 }, .through = light });
  const auto prefix = _path (partial, photo.image);
  _landmark (project_instance (prefix, *partial, light).value (), { 20, 10 },
             { 9.75, 4.75 });
  check (!project_instance (prefix, *partial, trim, &dormant));
  const instance late{ { 31 }, crop_settings{}, true };
  check (!project_instance (prefix, *partial, late.id, &late));
  const instance layer{ { 32 }, overlay_settings{ .layer = { {}, border } } };
  check (!project_instance (path, *request, layer.id, &layer));
}

void
_placement ()
{
  const cases::labels photo (128, 96);
  const auto image = photo.photo (
      { { light, ashift_settings{ .rotation = 90, .cl = .25f, .cr = .75f } },
        { trim, crop_settings{ .top = .25f, .bottom = .75f } } });
  const auto display = bind_target (image.output);
  for (const bool proof : { false, true })
    {
      render_options options{ .region = {},
                              .display = display_targets{ display } };
      if (proof)
        options.display->proof = display;
      else
        {
          options.uncropped = light;
          options.unframed.insert (trim);
        }
      const auto request = photo.request (image, options);
      const auto path = _path (request, photo.image);
      const auto turns = project_instance (path, *request, light).value ();
      const auto crop = project_instance (path, *request, trim).value ();
      check (crop.bounds.width == (proof ? 48 : 96));
      check (turns.map.bounds.height == (proof ? 64 : 128));
      _landmark (turns, { 39, 59 },
                 proof ? point_in<space::shown>{ 12, 7 }
                       : point_in<space::shown>{ 36, 39 });
      const instance duplicate{ { 12 }, ashift_settings{}, true };
      check (!project_instance (path, *request, duplicate.id, &duplicate));
    }
  const auto reduced
      = photo.request (image, { .region = {},
                                .grid = { .5 },
                                .purpose = render_purpose::export_file,
                                .resize_early = true });
  const auto path = _path (reduced, photo.image);
  const auto view = project_instance (path, *reduced, light).value ();
  check (view.bounds == input_area{ 0, 0, 64, 48 });
  _landmark (view, { 19.25, 29.25 }, { 5.75, 3.25 });
}

void
_sensor ()
{
  const cases::labels photo (120, 80);
  auto source = photo.image;
  source.facts = { .decoder = image_decoder::bayer,
                   .full = { 0, 0, 120, 80 },
                   .active = { 5, 3, 100, 60 },
                   .exif_orientation = 6,
                   .cfa = { { 0, 1, 1, 2 } },
                   .white = 1 };
  source.pixels = image_buffer::allocate (
      source.facts.full, { color_model::none, channel_role::sensor });
  auto image = photo.photo (
      { { light, rawprepare_settings{ .reference_gains
                                      = std::array{ 1.f, 1.f, 1.f, 1.f } } },
        { mirror, demosaic_settings{} } });
  image.input = source.facts.traits ();
  const auto request
      = photo.request (image, { .region = { 0, 0, 30, 50 }, .grid = { .5 } });
  const auto path = _path (request, source);
  const auto codes = project_instance (path, *request, light).value ();
  const auto mosaic = project_instance (path, *request, mirror).value ();
  check (codes.bounds == input_area{ 0, 0, 120, 80 }
         && mosaic.bounds == input_area{ 5, 3, 100, 60 });
  _landmark (codes, { 5, 3 }, { 29.25, -.25 });
  _landmark (mosaic, { 5, 3 }, { 29.25, -.25 });
}

void
_handles ()
{
  const cases::labels photo (64, 48);
  const liquify_settings a{ { { .point = { 20.f / 64, 24.f / 64 },
                                .radius = 8.f / 64,
                                .strength = 4.f / 64 } } };
  const liquify_settings b{ { { .point = { 18.f / 64, 24.f / 64 },
                                .radius = { 0, 8.f / 64 },
                                .strength = { 0, 8.f / 64 },
                                .coordinates = control_space::original } } };
  const auto image = photo.photo ({ { light, a }, { mirror, b } });
  const auto request = photo.request (image);
  const auto path = _path (request, photo.image);
  // the first stamp maps (18,24) to (20,24). the second stamp's tip at
  // (18,32) is outside it, making the local vector (-2,8)
  const auto handles
      = project_warp (path, *request, request->closure.root, image.stack[0])
            ->after;
  _landmark (handles, { 21, 20 }, { 20, 24 });
  const auto last
      = project_warp (path, *request, request->closure.root, image.stack[1])
            ->after;
  _landmark (last, { 20, 24 }, { 20, 24 });
  const auto input = project_instance (path, *request, light).value ();
  check (input.reverse ({ 20, 24 }).x < 21);
}

void
_retained ()
{
  const cases::labels photo (128, 96);
  liquify_settings warp;
  for (int n = 0; n < 32; ++n)
    warp.nodes.push_back (
        { .segment = n ? warp_segment::line : warp_segment::start,
          .point = { n % 2 ? .875f : .125f, .25f },
          .radius = .005f });
  const auto request = photo.request (photo.photo ({ { light, warp } }),
                                      { .region = { 0, 0, 128, 96 } });
  const memory_budget pool (4 << 20);
  auto path = _path (request, photo.image, pool);
  const auto bytes = pool.used ();
  std::println ("retained stamp path {} bytes", bytes);
  check (bytes >= 31 * 1499 * sizeof (warp_stamp));
  auto held = project_instance (path, *request, light);
  path.reset ();
  check (pool.used () == bytes);
  held.reset ();
  check (pool.used () == 0);
  for (int i = 0; i < 4; ++i)
    {
      const auto other = _path (request, photo.image, pool);
      check (pool.used () == bytes);
    }
  check (pool.used () == 0);
  const memory_budget tiny (bytes - 1);
  try
    {
      _path (request, photo.image, tiny);
      check (false);
    }
  catch (const std::bad_alloc &)
    {
      check (tiny.used () == 0);
    }
}
}

int
main ()
{
  for (const auto cache : { 0, 1 << 20 })
    {
      const memory_budget budget (8192);
      _replacement (cache, budget);
      check (budget.used () == 0);
    }
  _lens ();
  _insertion ();
  _placement ();
  _sensor ();
  _handles ();
  _retained ();
}
