/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "session/thumbnail.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

using namespace dt;

int
main ()
{
  cases::profile paths;
  const auto a = paths.home / "camera.dng", b = paths.home / "chart.tif";
  cases::write_bayer (a, true);
  cases::write_chart (b);
  catalog_store store (paths.database);
  edit_events events;
  const auto ids = import_photos (
      store, events, std::array{ prepare_import (a), prepare_import (b) });
  browse_session session;
  session.refresh (store);
  const auto page = session.page (0, 2);
  const auto monitor = bind_target (
      { DT_COLORSPACE_LIN_REC709, "", DT_INTENT_PERCEPTUAL, 0, 203 });
  const auto jpeg = capture_thumbnail (store, page, 0, thumbnail_kind::camera,
                                       10, monitor);
  const auto proxy
      = capture_thumbnail (store, page, 0, thumbnail_kind::proxy, 10, monitor);
  const auto edited = capture_thumbnail (store, page, 0,
                                         thumbnail_kind::edited, 10, monitor);
  const auto recycled = capture_thumbnail (
      store, page, 1, thumbnail_kind::edited, 10, monitor);
  auto preview = render_thumbnail (jpeg);
  if (preview.frame.scope
      || preview.frame.pixels.bounds () != pixel_rect{ 0, 0, 2, 2 }
      || current_thumbnail (session, edited, preview))
    return 1;
  const auto small = render_thumbnail (proxy);
  if (small.frame.scope
      || small.frame.pixels.bounds () != pixel_rect{ 0, 0, 2, 3 })
    return 2;

  work_queue queue;
  std::promise<void> release;
  auto task = queue.submit (
      [&] (std::stop_token stop)
        {
          release.get_future ().wait ();
          return render_thumbnail (edited, stop);
        });
  edit updated = **edited->root;
  updated.stack.push_back ({ instance_id{ 50 }, exposure_settings{ 2 } });
  const auto head = save_revision (store, events, edited->version,
                                   cases::valid (updated), edited->resources);
  cases::write_chart (a);
  session.refresh (store);
  release.set_value ();
  auto previous = task->get ();
  if (!head || previous.frame.scope
      || previous.frame.pixels.bounds () != pixel_rect{ 0, 0, 3, 5 }
      || previous.frame.target () != monitor
      || previous.ticket->version.head == head)
    return 3;
  if (current_thumbnail (session, recycled, previous)
      || current_thumbnail (session, edited, previous))
    return 4;
  try
    {
      capture_thumbnail (store, page, 0, thumbnail_kind::edited, 10, monitor);
      return 5;
    }
  catch (const std::invalid_argument &)
    {
    }
  const auto next = session.page (0, 2);
  try
    {
      capture_thumbnail (store, next, 0, thumbnail_kind::edited, 10, monitor);
      return 6;
    }
  catch (const std::invalid_argument &)
    {
    }
  const auto current
      = capture_thumbnail (store, next, 1, thumbnail_kind::edited, 4, monitor);
  auto now = render_thumbnail (current);
  if (!current_thumbnail (session, current, now)
      || now.frame.pixels.bounds ().width != 4
      || now.ticket->version.id != ids[1] || now.frame.scope)
    return 7;

  auto hdr = **current->root;
  hdr.output = { DT_COLORSPACE_PQ_REC2020, "", DT_INTENT_RELATIVE_COLORIMETRIC,
                 0, 1000 };
  if (!save_revision (store, events, current->version, cases::valid (hdr),
                      current->resources))
    return 8;
  session.refresh (store);
  const auto screen
      = bind_target ({ DT_COLORSPACE_PQ_REC2020, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 0, 600 });
  const auto photo = session.page (*session.position (ids[1]), 1);
  const auto load = [&] (thumbnail_kind kind, const bound_target &device)
    {
      return render_thumbnail (
                 capture_thumbnail (store, photo, 0, kind, 4, device))
          .frame;
    };
  const auto plain = load (thumbnail_kind::edited, screen);
  const auto measured = load (thumbnail_kind::edited_with_scope, screen);
  const auto linear = load (thumbnail_kind::edited_with_scope, monitor);
  if (plain.scope || !measured.scope || measured.target () != screen
      || measured.scope->target != measured.delivery
      || measured.scope->target.settings != hdr.output || !linear.scope
      || linear.scope->target != measured.scope->target
      || linear.target () != monitor)
    return 9;
  const auto &codes = measured.scope->codes;
  const auto bounds = plain.pixels.bounds ();
  if (codes.bounds () != bounds || measured.pixels.bounds () != bounds
      || codes.grid () != plain.pixels.grid () || codes.grid ().scale != .8
      || measured.pixels.grid () != codes.grid ()
      || linear.scope->codes.bounds () != bounds
      || linear.scope->codes.grid () != codes.grid ())
    return 10;
  for (int y = bounds.y; y < bounds.y + bounds.height; ++y)
    for (int x = bounds.x; x < bounds.x + bounds.width; ++x)
      for (int c = 0; c < plain.pixels.channels (); ++c)
        if (plain.pixels (x, y, c) != measured.pixels (x, y, c)
            || linear.scope->codes (x, y, c) != codes (x, y, c))
          return 11;

  const auto rejected = [&] (render_options options)
    {
      try
        {
          capture_request (*current->root, current->resources, options);
          return false;
        }
      catch (const std::invalid_argument &)
        {
          return true;
        }
    };
  render_options options{ bounds };
  options.scope = true;
  for (const auto purpose :
       { render_purpose::preview, render_purpose::export_file,
         render_purpose::thumbnail })
    {
      options.purpose = purpose;
      if (!rejected (options))
        return 12;
    }
  options.display = display_targets{ monitor, {} };
  options.purpose = render_purpose::export_file;
  if (!rejected (options))
    return 13;
  options.purpose = render_purpose::thumbnail;
  options.gamut = gamut_warning{};
  if (!rejected (options))
    return 14;
  options.gamut.reset ();
  options.raw = raw_warning{};
  if (!rejected (options))
    return 15;
}
