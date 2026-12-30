/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/views/slideshow.hpp"

#include <cmath>
#include <semaphore>
#include <source_location>

using namespace dt;

static void
_check (bool value,
        std::source_location site = std::source_location::current ())
{
  if (!value)
    g_error ("check failed at %u", site.line ());
}

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto limit = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < limit)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (ready (), site);
}

static void
_interval ()
{
  const auto until = g_get_monotonic_time () + 1100 * G_TIME_SPAN_MILLISECOND;
  _wait ([&] { return g_get_monotonic_time () >= until; });
}

static void
_send (const std::string &sequence)
{
  const auto command
      = "xdotool search --onlyvisible --name ^dt-slides$ windowfocus %1 "
        + sequence;
  int status;
  _check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                     &status, nullptr)
          && !status);
}

struct stall
{
  std::binary_semaphore release{ 0 };
  std::atomic<bool> entered = false, canceled = false;
};

int
main ()
{
  cases::profile paths;
  gtk_init ();

  catalog_store store (paths.database);
  edit_events events;
  work_queue queue (3);
  browse_session collection;
  try
    {
      slideshow empty (collection, queue, {}, [] {});
      return 2;
    }
  catch (const std::invalid_argument &)
    {
    }

  auto a = paths.home / "a.dng", b = paths.home / "b.tif",
       c = paths.home / "c.tif";
  cases::write_bayer (a);
  cases::write_chart (b);
  cases::write_chart (c, 6);
  auto edited = prepare_import (b);
  edited.defaults = present (insert_default (
      *edited.defaults, { instance_id{ 1 }, exposure_settings{ 1 } }));
  auto ids = import_photos (
      store, events,
      std::array{ prepare_import (a), edited, prepare_import (c) });
  ids.push_back (duplicate_version (store, events, ids[1]));
  ids.push_back (duplicate_version (store, events, ids[0]));
  collection.refresh (store);
  const auto frozen = collection.page (0, collection.size ());
  _check (collection.select (frozen.cell (1))
          && collection.focus (frozen.cell (0)));

  const auto narrow
      = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
  const auto wide = bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                                   DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
  auto engine = std::make_shared<render_dispatch> ();
  auto load = [path = paths.database,
               engine] (bound_target profile, std::shared_ptr<stall> gate = {})
    {
      return [=] (const browse_page &row, int extent, std::stop_token stop)
        {
          _check (extent > 0);
          auto reader = catalog_store::read_only (path);
          auto ticket = capture_thumbnail (
              reader, row, 0, thumbnail_kind::edited, extent, profile);
          if (gate && !gate->entered.exchange (true))
            {
              // a noninterruptible decode can succeed after its requester has
              // closed
              gate->release.acquire ();
              auto result = render_thumbnail (std::move (ticket), {}, engine);
              gate->canceled = stop.stop_requested ();
              return result;
            }
          return render_thumbnail (std::move (ticket), stop, engine);
        };
    };

  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-slides");
  gtk_window_set_default_size (window, 320, 240);
  std::unique_ptr<slideshow> show;
  const auto leave = [&]
    {
      gtk_window_set_child (window, nullptr);
      show.reset ();
    };
  show = std::make_unique<slideshow> (collection, queue, load (narrow), leave,
                                      1);
  gtk_window_set_child (window, show->widget ());
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (show->widget ());
  auto *picture
      = GTK_PICTURE (gtk_overlay_get_child (GTK_OVERLAY (show->widget ())));
  const auto visible = [&] { return gtk_picture_get_paintable (picture); };
  const auto ready = [&] { return !show->busy () && visible (); };
  _wait (ready);
  _check (show->current () == ids[1] && !show->playing ());
  _check (gdk_paintable_get_intrinsic_width (visible ()) == 5);
  auto *texture = GDK_TEXTURE (visible ());
  auto *download = gdk_texture_downloader_new (texture);
  gdk_texture_downloader_set_format (download, GDK_MEMORY_R32G32B32A32_FLOAT);
  gdk_texture_downloader_set_color_state (
      download, gdk_texture_get_color_state (texture));
  float pixels[3][5][4];
  gdk_texture_downloader_download_into (
      download, reinterpret_cast<guchar *> (pixels), sizeof pixels[0]);
  gdk_texture_downloader_free (download);
  _check (std::abs (pixels[2][0][0] - .125f) < .00001f
          && pixels[0][0][3] == .75f);

  // changing sort order must not move either the captured sequence or the
  // library anchor
  collection.refresh (store, { .descending = true });
  _check (collection.anchor () == ids[0]
          && collection.selection () == std::set{ ids[1] });
  auto old = std::make_shared<stall> ();
  show->set_loader (load (narrow, old));
  _wait ([&] { return old->entered.load (); });
  for (int i = 0; i < 100; ++i)
    _check (show->step (1) && show->step (-1));
  _check (show->step (1) && show->current () == ids[2] && !visible ());
  _wait (ready);
  _check (gdk_paintable_get_intrinsic_width (visible ()) == 3);
  old->release.release ();
  _wait ([&] { return old->canceled.load (); });
  _check (show->current () == ids[2]
          && gdk_paintable_get_intrinsic_width (visible ()) == 3);

  auto stale = std::make_shared<stall> ();
  show->set_loader (load (narrow, stale));
  _wait ([&] { return stale->entered.load (); });
  show->set_loader (load (wide));
  _wait (ready);
  stale->release.release ();
  _wait ([&] { return stale->canceled.load (); });
  gtk_test_widget_wait_for_draw (show->widget ());
  auto *color = gdk_color_state_get_rec2100_linear ();
  _check (gdk_color_state_equal (
      gdk_texture_get_color_state (GDK_TEXTURE (visible ())), color));
  gdk_color_state_unref (color);
  gtk_window_set_default_size (window, 360, 260);
  _wait (
      [&]
        { return gtk_widget_get_width (show->widget ()) >= 360 && ready (); });

  show->set_loader (
      [wrong = load (narrow)] (browse_page row, int size, std::stop_token stop)
        {
          ++row.generation;
          return wrong (row, size, stop);
        });
  _wait ([&] { return !show->busy (); });
  _check (!visible ());
  show->set_loader ([small = load (narrow)] (const browse_page &row, int size,
                                             std::stop_token stop)
                      { return small (row, size - 1, stop); });
  _wait ([&] { return !show->busy (); });
  _check (!visible ());
  show->set_loader (load (narrow));
  _wait (ready);

  _send ("key Left");
  _wait ([&] { return show->current () == ids[1]; });
  _send ("mousemove --window %1 80 90 click 1");
  _wait ([&] { return show->current () == ids[2]; });
  _send ("click 3 key Up");
  _wait ([&] { return show->current () == ids[1] && show->delay () == 2; });
  _send ("key Down Down");
  _wait ([&] { return show->delay () == 1; });

  auto slow = std::make_shared<stall> ();
  show->set_loader (load (narrow, slow));
  show->play ();
  _wait ([&] { return slow->entered.load (); });
  _check (show->current () == ids[2] && show->playing () && !visible ());
  _interval ();
  _check (show->current () == ids[2]);
  show->pause ();
  slow->release.release ();
  _wait (ready);
  _interval ();
  _check (show->current () == ids[2] && !show->playing ());
  _send ("key space");
  _wait (
      [&]
        {
          return show->playing () && show->current () == ids[3] && visible ();
        });
  _wait ([&] { return show->current () == ids[4] && visible (); });
  _check (!show->step (1) && !show->playing ());
  auto hidden = std::make_shared<stall> ();
  show->set_loader (load (narrow, hidden));
  _wait ([&] { return hidden->entered.load (); });
  gtk_widget_set_visible (show->widget (), false);
  _check (!show->busy () && !visible ());
  hidden->release.release ();
  _wait ([&] { return hidden->canceled.load (); });
  gtk_test_widget_wait_for_draw (GTK_WIDGET (window));
  _check (!show->busy () && !visible ());
  gtk_widget_set_visible (show->widget (), true);
  _wait (ready);
  _check (show->current () == ids[4] && !show->playing ());
  _check (show->step (-3) && show->current () == ids[1]);
  _wait (ready);
  _send ("key space");
  _wait (
      [&]
        {
          return show->playing () && show->current () == ids[2] && visible ();
        });
  _send ("click 3");
  _wait ([&] { return show->playing () && show->current () == ids[1]; });
  _send ("click 1");
  _wait ([&] { return show->playing () && show->current () == ids[2]; });
  auto leaving = std::make_shared<stall> ();
  show->set_loader (load (narrow, leaving));
  _wait ([&] { return leaving->entered.load (); });
  _send ("key Escape");
  _wait ([&] { return !show; });
  leaving->release.release ();
  _wait ([&] { return leaving->canceled.load (); });
  _check (collection.anchor () == ids[0]
          && collection.selection () == std::set{ ids[1] });

  auto closing = std::make_shared<stall> ();
  show = std::make_unique<slideshow> (collection, queue,
                                      load (narrow, closing), leave, 1);
  gtk_window_set_child (window, show->widget ());
  _wait ([&] { return closing->entered.load (); });
  gtk_window_destroy (window);
  _check (!show->busy () && !show->playing ());
  show.reset ();
  closing->release.release ();
  queue.drain ();
  _check (closing->canceled.load ());
  _interval ();
}
