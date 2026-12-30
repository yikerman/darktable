/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/CAMERA/device.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/live_view.hpp"
#include "ui/views/tethering.hpp"

#include <cstring>
#include <fstream>
#include <source_location>

using namespace dt;
using namespace dt::camera;
using namespace dt::camera::test;

static void
_require (bool ok,
          std::source_location site = std::source_location::current ())
{
  if (!ok)
    g_error ("check failed at %u", site.line ());
}

static void
_wait (auto done, std::source_location site = std::source_location::current ())
{
  const auto until = g_get_monotonic_time () + G_TIME_SPAN_SECOND * 5;
  while (!done () && g_get_monotonic_time () < until)
    {
      g_main_context_iteration (nullptr, false);
      g_usleep (1000);
    }
  _require (done (), site);
}

static GtkWidget *
_find (GtkWidget *parent, const char *label)
{
  if (GTK_IS_EXPANDER (parent))
    gtk_expander_set_expanded (GTK_EXPANDER (parent), true);
  if (GTK_IS_BUTTON (parent)
      && (!g_strcmp0 (gtk_button_get_label (GTK_BUTTON (parent)), label)
          || !g_strcmp0 (gtk_widget_get_tooltip_text (parent), label)))
    return parent;
  for (auto *w = gtk_widget_get_first_child (parent); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *result = _find (w, label))
      return result;
  return nullptr;
}

static GtkWidget *
_field (GtkWidget *parent, const char *label)
{
  if (GTK_IS_LABEL (parent)
      && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (parent)), label))
    return gtk_label_get_mnemonic_widget (GTK_LABEL (parent));
  for (auto *w = gtk_widget_get_first_child (parent); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *result = _field (w, label))
      return result;
  return nullptr;
}

static void
_press (GtkWidget *root, const char *label)
{
  auto *button = _find (root, label);
  if (!button || !gtk_widget_is_sensitive (button))
    g_error ("unavailable control %s", label);
  g_signal_emit_by_name (button, "clicked");
}

static void
_display (const bound_target &monitor)
{
  auto picture = [&] (float r, float g, float b, float alpha)
    {
      auto pixel = image_buffer::allocate (
          { 0, 0, 100, 100 }, { color_model::rgb, channel_role::alpha });
      for (int y = 0; y < 100; ++y)
        for (int x = 0; x < 100; ++x)
          {
            pixel (x, y, 0) = r;
            pixel (x, y, 1) = g;
            pixel (x, y, 2) = b;
            pixel (x, y, 3) = alpha;
          }
      return render_frame{ pixel, monitor, {}, DT_COLORSPACE_LIN_REC709 };
    };
  const auto image = picture (1, 0, 0, 1);
  const auto reference = picture (0, 0, 1, .5f);
  live_view live;
  live.show (image);
  live.compare (reference);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, 100, 100);
  auto *cr = cairo_create (surface);
  const auto paint = [&]
    {
      auto *snapshot = gtk_snapshot_new ();
      live.paint (snapshot, 100, 100, 1, true);
      g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
      _require (node);
      gsk_render_node_draw (node, cr);
    };
  auto at = [&] (int x)
    {
      std::uint32_t color;
      cairo_surface_flush (surface);
      auto *bytes = cairo_image_surface_get_data (surface);
      std::memcpy (&color,
                   bytes + cairo_image_surface_get_stride (surface) * 30
                       + 4 * x,
                   sizeof (color));
      return color;
    };
  paint ();
  auto pixel = at (30);
  const int red = (pixel >> 16) & 255, blue = pixel & 255;
  _require ((pixel >> 24) == 255 && !((pixel >> 8) & 255)
            && std::abs (red - 127.5) <= .5 && std::abs (blue - 127.5) <= .5);
  live.split = true;
  paint ();
  _require ((at (70) & 0xfffeffff) == 0xfffe0000 && at (30) == pixel);
  live.drag (drag_phase::begin, { 50, 30 });
  live.drag (drag_phase::update, { 90, 30 });
  paint ();
  _require (at (70) == pixel);
  live.drag (drag_phase::cancel, {});
  paint ();
  _require ((at (70) & 0xfffeffff) == 0xfffe0000 && live.divide == .5);
  _require (at (10) == 0xff333333);
  live.zoom = true;
  paint ();
  _require ((at (10) & 0xfffeffff) == 0xfffe0000
            && (at (30) & 0xfffeffff) == 0xfffe0000);
  live.zoom = false;
  const auto ops = live_view::operators ();
  _require (ops.size () == 19);
  for (unsigned i = 0; i < ops.size (); ++i)
    {
      live.mode = i;
      live.rotation = i % 4;
      live.side = (i + 1) % 4;
      live.mirror = i % 2;
      paint ();
      _require (cairo_status (cr) == CAIRO_STATUS_SUCCESS);
    }
  _require (reference.pixels (0, 0, 3) == .5f
            && image.pixels (0, 0, 3) == 1.f);
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  const auto monitor
      = bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                       DT_INTENT_RELATIVE_COLORIMETRIC, 1, 203 });
  _display (monitor);

  catalog_store db (paths.database);
  edit_events events;
  browse_session browse;
  browse.refresh (db);
  const auto owner = std::this_thread::get_id ();
  int changed = 0;
  auto listen = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto *notice = std::get_if<catalog_change> (&event))
            {
              _require (std::this_thread::get_id () == owner);
              changed += notice->versions.size ();
              browse.refresh (db);
            }
        });
  work_queue workers (3);
  auto source = std::make_shared<state> ();
  auto load = [monitor, path = paths.database] (
                  const browse_page &page, int extent, std::stop_token stop)
    {
      auto store = catalog_store::read_only (path);
      return render_thumbnail (capture_thumbnail (store, page, 0,
                                                  thumbnail_kind::edited,
                                                  extent, monitor),
                               stop);
    };
  const auto config = paths.config / "darktable" / "camera-gtk4.ini";
  {
    tether_view preferences (paths.database, events, browse, workers, load,
                             monitor, {}, simulated (source));
    auto *settings = preferences.widget ();
    auto *code = GTK_EDITABLE (_field (settings, "jobcode"));
    gtk_editable_set_text (code, "..");
    _press (settings, "apply camera preferences");
    _require (!std::filesystem::exists (config));
    gtk_editable_set_text (code, "winter");
    gtk_spin_button_set_value (
        GTK_SPIN_BUTTON (_field (settings, "live view fps")), 22);
    _press (settings, "apply camera preferences");
    _require (std::filesystem::exists (config));
    gtk_editable_set_text (code, "unsaved");
  }
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_default_size (window, 960, 640);
  auto view = std::make_unique<tether_view> (
      paths.database, events, browse, workers, load, monitor,
      import_options{ .copy_to = paths.output }, simulated (source));
  auto *root = view->widget ();
  _require (std::string (gtk_editable_get_text (
                GTK_EDITABLE (_field (root, "jobcode"))))
            == "winter");
  _require (gtk_spin_button_get_value_as_int (
                GTK_SPIN_BUTTON (_field (root, "live view fps")))
            == 22);
  gtk_window_set_child (window, root);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (view->canvas ());
  _require (!source->opened && !view->connected ());
  _press (root, "detect cameras");
  _wait ([&] { return !view->busy (); });
  _press (root, "connect");
  _wait ([&] { return view->connected (); });
  _require (source->opened == 1);
  _press (root, "capture");
  _wait ([&] { return changed == 1 && !view->busy (); });
  _require (source->clicks == 1 && browse.size () == 1 && browse.anchor ());
  source->event_ready = true;
  _wait ([&] { return changed == 2 && !view->busy (); });
  _require (source->clicks == 1 && browse.size () == 2);

  source->stall = true;
  _press (root, "toggle live view");
  _wait ([&] { return source->frames == 1; });
  _require (source->entered.try_acquire_for (std::chrono::seconds (1)));
  _press (root, "disconnect");
  _require (!view->connected ());
  _press (root, "connect");
  _wait ([&] { return view->connected (); });
  _press (root, "toggle live view");
  _wait ([&] { return source->frames >= 3; });
  source->proceed.release ();
  _wait ([&] { return source->closed == 1 && source->frames >= 4; });
  _require (view->connected ());
  _press (root, "flip live view horizontally");
  _press (root, "rotate 90 degrees CCW");
  _press (root, "rotate 90 degrees CW");
  _press (root, "zoom live view");
  _wait ([&] { return source->zoom == 5 && !view->busy (); });
  _press (root, "zoom live view");
  _wait ([&] { return source->zoom == 1 && !view->busy (); });
  _press (root, "run autofocus");
  _wait ([&] { return !view->busy (); });
  view->set_monitor (monitor, load);
  source->lost = true;
  _wait ([&] { return !view->connected () && source->closed == 2; });
  source->lost = false;
  _require (!gtk_widget_is_sensitive (_find (root, "connect")));
  _press (root, "detect cameras");
  _wait ([&] { return !view->busy (); });
  _press (root, "connect");
  _wait ([&] { return view->connected (); });
  source->block_file = true;
  _press (root, "capture");
  _wait ([&] { return source->clicks == 2; });
  _require (source->entered.try_acquire_for (std::chrono::seconds (1)));
  gtk_window_destroy (window);
  view.reset ();
  source->proceed.release ();
  workers.drain ();
  _require (source->closed == 3 && changed == 2);
  browse.refresh (db);
  _require (browse.size () == 3);
  std::ofstream (config) << "[session]\njobcode=invalid\nfilename=file\nfps="
                            "200\nlabels=iso;ISO;\n";
  tether_view recovered (paths.database, events, browse, workers, load,
                         monitor, {}, simulated (source));
  auto *code = GTK_EDITABLE (_field (recovered.widget (), "jobcode"));
  _require (std::string (gtk_editable_get_text (code)) == "capture job");
}
