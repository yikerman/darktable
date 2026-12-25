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
  if (preview.frame.pixels.bounds () != pixel_rect{ 0, 0, 2, 2 }
      || current_thumbnail (session, edited, preview))
    return 1;
  if (render_thumbnail (proxy).frame.pixels.bounds ()
      != pixel_rect{ 0, 0, 2, 3 })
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
  if (!head || previous.frame.pixels.bounds () != pixel_rect{ 0, 0, 3, 5 }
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
      || now.ticket->version.id != ids[1])
    return 7;
}
