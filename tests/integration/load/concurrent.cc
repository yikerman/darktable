/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/blurs/settings.h"
#include "ops/exposure/settings.h"
#include "ops/overlay/settings.h"
#include "runtime/dispatch.h"
#include "session/edited_export.h"
#include "session/session_store.h"
#include "session/thumbnail.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

using namespace dt;

static bool
_same (const image_buffer &a, const image_buffer &b)
{
  const auto r = a.bounds ();
  if (r != b.bounds () || a.grid () != b.grid () || a.format () != b.format ())
    return false;
  for (int y = r.y; y < r.y + r.height; ++y)
    for (int x = r.x; x < r.x + r.width; ++x)
      for (int c = 0; c < 4; ++c)
        if (!(std::abs (a (x, y, c) - b (x, y, c)) <= (c == 3 ? 0 : .00002f)))
          return false;
  return true;
}

static edit
_image (source_id source)
{
  const instance_id a{ 4 };
  const mask_id shared{ 3 };
  edit image{};
  image.working = DT_COLORSPACE_LIN_REC709;
  image.source = source;
  image.output.type = DT_COLORSPACE_LIN_REC709;
  image.stack = { { a, exposure_settings{ 1 }, true, shared },
                  { instance_id{ 5 }, exposure_settings{ -1 }, true, shared },
                  { instance_id{ 6 }, defaults ("colorize") },
                  { instance_id{ 7 }, defaults ("velvia") },
                  { instance_id{ 8 }, blurs_settings{} } };
  image.masks.emplace (
      shared,
      mask{ a, threshold{ guide::candidate, channel::red, .5f }, .5f });
  return image;
}

int
main (int argc, char **argv)
{
  cases::profile profile;
  const auto device = argc == 1 ? backend::cpu
                      : std::string_view (argv[1]) == "opencl"
                          ? backend::opencl
                          : backend::vulkan;
  constexpr pixel_rect region{ 7, 13, 97, 65 };
  constexpr std::size_t mib = 1024 * 1024;
  const execution_options policy{ device, 48, 24 * mib, 4 * mib };
  auto engine = std::make_shared<render_dispatch> (policy);
  auto pixels = image_buffer::allocate (
      region, { color_model::rgb, channel_role::alpha });
  for (int y = 13; y < 78; ++y)
    for (int x = 7; x < 104; ++x)
      for (int c = 0; c < 4; ++c)
        pixels (x, y, c) = cases::chart[(x + y) % 15][c];

  const pinned_source original (std::array<std::uint8_t, 1>{ 9 });
  input_facts facts{};
  facts.full = facts.active = region;
  facts.working = DT_COLORSPACE_LIN_REC709;
  const decoded_image decoded{ original.id (), facts, pixels };
  revision_resources available;
  available.originals.emplace (original.id (), original);
  edit_session editor (cases::valid (_image (original.id ())));
  auto request = capture_request (editor.current (), available, { region });
  const auto cold = evaluate_photo (request, decoded);
  render_stats stats;
  const auto initial = engine->render (request, decoded, {}, &stats);
  if (!_same (initial.pixels, cold.pixels) || stats.reused
      || stats.tiles.tiles != 6)
    return 1;
  if (device != backend::cpu
      && (stats.tiles.device_tiles != stats.tiles.tiles
          || !stats.tiles.uploaded || !stats.tiles.downloaded
          || stats.tiles.retry_code))
    return 2;
  const auto traffic = stats.tiles;
  auto changed = *editor.current ();
  cases::set (changed.stack[0].params, &exposure_settings::ev, .5f);
  editor.apply (cases::valid (changed));
  auto other = capture_request (editor.current (), available, { region });
  if (_same (engine->render (other, decoded).pixels, cold.pixels))
    return 3;
  editor.undo ();
  render_options preview{ region };
  preview.measurements = {
    { measurement_kind::picker, measurement_space::working, { 7, 13, 1, 1 } }
  };
  auto again = capture_request (editor.current (), available, preview);
  auto hit = engine->render (again, decoded, {}, &stats);
  if (!stats.reused || !_same (hit.pixels, cold.pixels)
      || hit.observations.size () != 1)
    return 4;

  std::stop_source canceled;
  canceled.request_stop ();
  try
    {
      engine->render (request, decoded, canceled.get_token ());
      return 5;
    }
  catch (const job_canceled &)
    {
    }
  try
    {
      render_dispatch ({ device, 48, 256, 0 }).render (request, decoded);
      return 6;
    }
  catch (const std::bad_alloc &)
    {
    }

  const auto path = profile.home / "photo.tif";
  cases::write_chart (path);
  work_queue workers (3);
  std::promise<void> release;
  auto barrier = workers.submit ([&] (std::stop_token)
                                   { release.get_future ().wait (); });
  std::optional<pinned_export> captured;
  thumbnail_ticket thumb;
  const auto output = profile.output / "pinned.tif";
  {
    catalog_store store (profile.database);
    edit_events events;
    const auto a = import_source (store, events, path);
    const auto b = duplicate_version (store, events, a);
    auto layer = document_session::open (store, b);
    layer.editor.apply (cases::valid (_image (layer.version ().source)));
    if (!layer.save (store, events))
      return 7;
    auto unsaved = document_session::open (store, a);
    auto edit = *unsaved.editor.current ();
    edit.working = DT_COLORSPACE_LIN_REC709;
    edit.output.type = DT_COLORSPACE_LIN_REC709;
    edit.stack
        = { { instance_id{ 20 }, overlay_settings{ { layer.version ().head,
                                                     instance_id{ 4 } } } } };
    unsaved.editor.apply (cases::valid (edit));
    unsaved.resources.revisions.emplace (*layer.version ().head,
                                         layer.editor.current ());
    captured = pin_export (unsaved.editor.current (), unsaved.resources,
                           { { 0, 0, 5, 3 } }, { output });
    captured->execution = engine;
    browse_session browse;
    browse.refresh (store);
    thumb = capture_thumbnail (store, browse.page (0, 2), 1,
                               thumbnail_kind::edited, 4,
                               bind_target (edit.output));
    if (!remove_version (store, events, b))
      return 8;
  }
  std::filesystem::remove (path);
  auto deliver = submit_export (workers, std::move (*captured), deliver_file);
  auto small
      = workers.submit ([&] (std::stop_token stop)
                          { return render_thumbnail (thumb, stop, engine); });
  auto first
      = workers.submit ([&] (std::stop_token stop)
                          { return engine->render (again, decoded, stop); });
  auto second
      = workers.submit ([&] (std::stop_token stop)
                          { return engine->render (other, decoded, stop); });
  release.set_value ();
  barrier->get ();
  workers.drain ();
  if (deliver->get ().status != file_status::delivered
      || small->get ().frame.pixels.bounds ().width != 4)
    return 9;
  if (!_same (first->get ().pixels, cold.pixels)
      || !_same (second->get ().pixels,
                 evaluate_photo (other, decoded).pixels))
    return 10;
  const auto exported
      = decode_source (pinned_source::read (output).value (),
                       decode_quality::full, DT_COLORSPACE_LIN_REC709);
  if (!(std::abs (exported.rgb () (0, 0, 0) - .4296875f) < 1e-6f))
    return 11;

  using clock = std::chrono::steady_clock;
  std::vector<double> elapsed;
  const auto start = clock::now ();
  for (int i = 0; i < 12; ++i)
    {
      engine->clear ();
      const auto before = clock::now ();
      const auto result = engine->render (request, decoded);
      elapsed.push_back (
          std::chrono::duration<double, std::milli> (clock::now () - before)
              .count ());
      if (!_same (result.pixels, cold.pixels))
        return 12;
    }
  const auto per_second
      = elapsed.size ()
        / std::chrono::duration<double> (clock::now () - start).count ();
  if (engine->peak () > policy.work_bytes + policy.cache_bytes)
    return 13;
  std::ranges::sort (elapsed);
  std::printf ("97x65 %zu tiles, peak charged %zu bytes, upload %zu download "
               "%zu, median %.3f ms max %.3f ms %.2f frames/s\n",
               traffic.tiles, engine->peak (), traffic.uploaded,
               traffic.downloaded, elapsed[6], elapsed.back (), per_second);
}
