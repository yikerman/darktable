/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorzones/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/PICKER_CONTROLS/widgets.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

#include <format>
#include <semaphore>

using namespace dt;
using namespace dt::ops;
using cases::check;

namespace
{
void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 10 * G_TIME_SPAN_SECOND;
  do
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      if (ready ())
        return;
      g_usleep (1000);
    }
  while (g_get_monotonic_time () < end);
  check (false, at);
}

std::vector<unsigned char>
_graph (GtkWidget *graph)
{
  gtk_test_widget_wait_for_draw (graph);
  const int w = gtk_widget_get_width (graph),
            h = gtk_widget_get_height (graph);
  g_autoptr (GdkPaintable) paintable = gtk_widget_paintable_new (graph);
  auto *snapshot = gtk_snapshot_new ();
  gdk_paintable_snapshot (paintable, GDK_SNAPSHOT (snapshot), w, h);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  std::vector<unsigned char> data (4 * w * h);
  auto *surface = cairo_image_surface_create_for_data (
      data.data (), CAIRO_FORMAT_ARGB32, w, h, 4 * w);
  auto *cr = cairo_create (surface);
  gsk_render_node_draw (node, cr);
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  return data;
}

void
_send (const std::string &sequence)
{
  const std::string command = "xdotool search --onlyvisible --name "
                              "^dt-zone-input$ windowraise windowfocus --sync "
                              + sequence;
  g_print ("%s\n", command.c_str ());
  int status;
  check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                    &status, nullptr)
         && !status);
}
}

int
main ()
{
  cases::profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.zones", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  const auto file = paths.output / "chart.tif";
  cases::write_chart (file);
  const auto photo = import_source (store, events, file);
  constexpr instance_id target{ 1 };
  auto doc = document_session::open (store, photo);
  auto root = *doc.editor.current ();
  root.working = DT_COLORSPACE_LIN_REC709;
  root.stack
      = { { target, colorzones_settings{ .channel = zone_axis::lightness } } };
  doc.editor.apply (cases::valid (root));
  check (doc.save (store, events));
  darkroom room (app, store, events, workers);
  gtk_window_set_title (room.window (), "dt-zone-input");
  check (room.open (photo));
  const auto ready = [&] { return !room.busy () && room.error ().empty (); };
  _wait (ready);
  auto *canvas = room.canvas ();
  gtk_test_widget_wait_for_draw (canvas);
  check (room.panels ()->focus (target));
  auto *row = gtk_widget_get_first_child (
      gtk_widget_get_parent (room.panels ()->field (target, "channel")));
  auto *tabs = gtk_widget_get_first_child (row);
  auto *picker = gtk_widget_get_next_sibling (tabs);
  auto *create = gtk_widget_get_next_sibling (picker);
  auto *graph = gtk_widget_get_next_sibling (row);
  auto *options
      = gtk_widget_get_next_sibling (gtk_widget_get_next_sibling (graph));
  auto *mask = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (options));
  _wait ([&] { return gtk_widget_get_mapped (graph) && ready (); });
  check (gtk_widget_is_sensitive (picker) && gtk_widget_is_sensitive (create));
  auto &editor = room.current ()->document.editor;
  const auto initial = editor.current ();
  const auto curve = [&]
    {
      return editor.current ()
          ->stack.front ()
          .params.as<colorzones_settings> ()
          .curves[0];
    };
  const auto move = [&] (GtkWidget *widget, pixel_point p)
    {
      graphene_point_t from{ float (p.x), float (p.y) }, to{};
      check (gtk_widget_compute_point (widget, GTK_WIDGET (room.window ()),
                                       &from, &to));
      const int scale = gtk_widget_get_scale_factor (widget);
      return std::format (" mousemove --window %1 {} {} ",
                          std::lround (scale * to.x),
                          std::lround (scale * to.y));
    };
  const auto at = [&] (double x)
    {
      return move (canvas,
                   canvas_mapping (canvas).value ().forward ({ x, 1. }));
    };
  const auto click = [&] (GtkWidget *button)
    {
      g_signal_emit_by_name (button, "clicked");
      _wait (ready);
    };
  const auto active = [] (GtkWidget *button)
    { return gtk_widget_has_css_class (button, "active"); };
  _wait (
      [&]
        {
          return ready ()
                 && room.view ()->accepted ()->frame->readings.contains (
                     target);
        });
  const auto histogram = _graph (graph);
  click (picker);
  check (active (picker));
  auto *samples = room.color_picker ();
  auto *add = cases::picker_widget (samples, "add sample");
  check (gtk_widget_get_sensitive (add));
  const auto initial_marker = _graph (graph);
  _send (at (1));
  _wait (ready);
  check (_graph (graph) == initial_marker);
  _send ("mousedown 1");
  _wait ([&] { return ready () && _graph (graph) != initial_marker; });
  const auto green = _graph (graph);
  _send (at (2));
  _wait ([&] { return ready () && _graph (graph) != green; });
  const auto blue = _graph (graph);
  _send ("mouseup 1");
  _wait (ready);
  check (green != blue && blue != histogram);
  _send (at (1) + "keydown ctrl click 1 keyup ctrl");
  _wait ([&] { return ready () && _graph (graph) != blue; });
  const auto area = _graph (graph);
  check (active (picker) && area != blue && area != green);
  _send (at (0) + "keydown ctrl click 1 keyup ctrl");
  _wait ([&] { return ready () && _graph (graph) == blue; });
  check (active (picker) && editor.current () == initial);
  click (picker);
  check (!active (picker));
  const auto over_picker
      = move (picker, { gtk_widget_get_width (picker) * .5,
                        gtk_widget_get_height (picker) * .5 });
  _send (over_picker + "keydown ctrl click 1");
  _wait ([&] { return ready () && active (picker); });
  _send ("keyup ctrl");
  _wait (ready);
  check (_graph (graph) == area);
  click (picker);
  check (!active (picker));
  click (picker);
  check (active (picker));
  click (cases::picker_widget (samples, "pick color from image"));
  check (!active (picker));
  _send (at (0) + "click 1");
  _wait (ready);
  check (gtk_widget_is_sensitive (add));
  click (add);
  auto *remove = cases::picker_widget (samples, "remove sample");
  auto *lock = GTK_TOGGLE_BUTTON (gtk_widget_get_prev_sibling (remove));
  gtk_toggle_button_set_active (lock, true);
  _wait (ready);
  click (picker);
  check (active (picker) && _graph (graph) != blue);
  click (remove);
  check (_graph (graph) == blue);
  check (room.key (GDK_KEY_Escape, {}) && !active (picker));
  _wait (ready);
  check (editor.current () == initial && _graph (graph) == histogram);

  click (create);
  for (const auto &[key, y] :
       std::array{ std::pair{ "ctrl", .7 }, std::pair{ "shift", .3 } })
    {
      check (active (create));
      _send (at (1) + "mousedown 1 " + at (3) + "keydown " + key
             + " mouseup 1 keyup " + key);
      _wait (
          [&]
            {
              return ready ()
                     && std::ranges::any_of (
                         curve (),
                         [=] (knot p) { return std::abs (p.y - y) < 1e-5; });
            });
      // green and blue use the linear Rec.709 D50 Y coefficients
      const double center
          = (.5 * 116 * (std::cbrt (.7168786) + std::cbrt (.0606169)) - 16)
            / 100;
      const auto points = curve ();
      check (std::ranges::any_of (points,
                                  [=] (knot p)
                                    {
                                      return std::abs (p.x - center) < 1e-4
                                             && std::abs (p.y - y) < 1e-5;
                                    }));
    }
  check (room.key (GDK_KEY_Escape, {}));
  _wait (ready);
  const auto edited = editor.current ();
  gtk_toggle_button_set_active (mask, true);
  _wait (ready);
  check (room.view ()->accepted ()->frame->mask_displayed);
  check (room.key (GDK_KEY_Escape, {}));
  _wait (ready);
  check (!room.view ()->accepted ()->frame->mask_displayed);
  check (editor.current () == edited);

  const auto before = _graph (graph);
  bypass_canvas (canvas, true);
  _send (move (graph, { gtk_widget_get_width (graph) * .5,
                        gtk_widget_get_height (graph) * .15 })
         + "click 4");
  _wait (ready);
  bypass_canvas (canvas, false);
  gtk_widget_queue_draw (graph);
  check (_graph (graph) != before && editor.current () == edited);
  click (picker);
  std::binary_semaphore entered (0), release (0);
  (void)workers.submit (
      [&] (std::stop_token)
        {
          entered.release ();
          release.acquire ();
          return 0;
        });
  entered.acquire ();
  _send (at (1) + " click 1");
  _wait ([&] { return room.busy (); });
  check (!gtk_widget_get_sensitive (add));
  room.set_proof (bind_target (root.output));
  release.release ();
  _wait (ready);
  check (!active (picker) && !gtk_widget_get_sensitive (add));
  click (picker);
  check (active (picker));
  auto button = gtk::hold (picker);
  room.set_panels (editor_panels ());
  _wait (ready);
  check (!active (button.get ()) && editor.current () == edited);
}
