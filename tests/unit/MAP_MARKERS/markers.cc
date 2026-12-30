/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"
#include "ui/views/map.hpp"

#include <cmath>
#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;

static std::vector<graphene_rect_t>
_pictures (GtkWidget *canvas, GdkColorState *expected = nullptr)
{
  auto *snapshot = gtk_snapshot_new ();
  GTK_WIDGET_GET_CLASS (canvas)->snapshot (canvas, snapshot);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  std::vector<graphene_rect_t> images;
  // only the photographs are textures on the offline grid
  if (node && gsk_render_node_get_node_type (node) == GSK_CONTAINER_NODE)
    for (guint i = 0; i < gsk_container_node_get_n_children (node); ++i)
      {
        auto *child = gsk_container_node_get_child (node, i);
        if (gsk_render_node_get_node_type (child) == GSK_TEXTURE_NODE)
          {
            gsk_render_node_get_bounds (child, &images.emplace_back ());
            auto *texture = gsk_texture_node_get_texture (child);
            const auto edge = std::max (gdk_texture_get_width (texture),
                                        gdk_texture_get_height (texture));
            check (edge == 128 * gtk_widget_get_scale_factor (canvas));
            if (expected)
              check (gdk_color_state_equal (
                  gdk_texture_get_color_state (texture), expected));
          }
      }
  return images;
}

static std::string
_move (GtkWidget *canvas, double x, double y)
{
  auto *window = GTK_WIDGET (gtk_widget_get_root (canvas));
  const graphene_point_t local{ float (x), float (y) };
  graphene_point_t p;
  check (gtk_widget_compute_point (canvas, window, &local, &p));
  const int scale = gtk_widget_get_scale_factor (canvas);
  return std::format ("mousemove --window %1 {} {} ", int (p.x * scale),
                      int (p.y * scale));
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.mapmarkers", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  auto &browse = d.browse ();
  std::vector<photo_import> input;
  for (int n = 0; n < 3; ++n)
    {
      const auto file = paths.output / std::format ("{}.ppm", n);
      std::ofstream (file, std::ios::binary)
          << (n == 1 ? "P6\n400 600\n255\n" : "P6\n600 400\n255\n")
          << std::string (3 * 600 * 400, char ('A' + n));
      input.push_back (prepare_import (file));
      input.back ().metadata["gps"] = n ? "51.54,-0.08" : "51.5,-0.16";
    }
  const auto ids = import_photos (d.store (), d.events (), input);
  wait ([&] { return !d.busy () && browse.size () == 3; });
  const auto original = geo::read_photos (d.store ());
  const auto a = ids[0], b = ids[1], c = ids[2];
  auto *window = GTK_WIDGET (d.window ());
  const int scale = gtk_widget_get_scale_factor (window);
  send (std::format ("windowsize %1 {} {}", 1440 * scale, 960 * scale));
  wait ([&] { return gtk_widget_get_height (window) == 960; });
  browse.select (selection_set::all);
  check (d.show ("map"));
  auto &map = map_view::current (d);
  auto *canvas = map.canvas ();
  auto settle = [&]
    {
      gtk_test_widget_wait_for_draw (canvas);
      wait ([&] { return !d.busy (); });
    };
  settle ();
  const auto initial = map.viewport ();
  check (initial.zoom == 13
         && std::abs (initial.center.latitude - 51.524) < 1e-8
         && std::abs (initial.center.longitude + .116) < 1e-8);
  const auto p = initial.project (*original.at (a).gps);
  const auto q = initial.project (*original.at (b).gps);
  check (std::abs (q.x - p.x - 466.034) < .01
         && std::abs (q.y - p.y + 374.480) < .01);
  const auto profile = d.monitor ();
  d.set_monitor (bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                                DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 }));
  settle ();
  g_autoptr (GdkColorState) wide = gdk_color_state_get_rec2100_linear ();
  const auto images = _pictures (canvas, wide);
  check (images.size () == 2);
  for (const auto &image : images)
    {
      const auto &pin = image.origin.x < initial.width / 2 ? p : q;
      const auto landscape = image.origin.x < initial.width / 2;
      check (image.size.width == (landscape ? 128 : 85)
             && image.size.height == (landscape ? 85 : 128)
             && std::abs (image.origin.x - pin.x - 2) <= .5
             && std::abs (image.origin.y + image.size.height - pin.y + 15)
                    <= .5);
    }
  d.set_monitor (profile);
  settle ();
  check (_pictures (canvas).size () == 2);
  for (const auto &key :
       std::array{ accelerator{ GDK_KEY_s, GDK_SHIFT_MASK },
                   accelerator{ GDK_KEY_s, GDK_CONTROL_MASK },
                   accelerator{ GDK_KEY_Right },
                   accelerator{ GDK_KEY_Left, GDK_CONTROL_MASK },
                   accelerator{ GDK_KEY_z, GDK_CONTROL_MASK },
                   accelerator{ GDK_KEY_y, GDK_CONTROL_MASK } })
    check (bool (d.actions ().match (key, "map")));
  auto input_event = [&] (const std::string &input)
    {
      send (input);
      run_for (.09);
      settle ();
    };
  const auto away = _move (canvas, initial.width / 2., initial.height / 2.);
  input_event ("windowfocus --sync " + away + "key Right");
  check (std::abs (map.viewport ().project (initial.center).x
                   - initial.width * .5 + 10)
         < 1e-6);
  input_event ("key ctrl+Left");
  check (std::abs (map.viewport ().project (initial.center).x
                   - initial.width * .5 - 90)
         < 1e-6);
  input_event ("key ctrl+Right Left");
  check (std::abs (map.viewport ().center.longitude - initial.center.longitude)
         < 1e-8);

  auto popup = [&]
    {
      input_event ("key shift+s");
      check (find (
          canvas, [] (GtkWidget *w)
            { return GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w); }));
    };
  popup ();
  input_event ("key Escape");
  check (_pictures (canvas).size () == 2);
  popup ();
  input_event ("key Down Return");
  check (_pictures (canvas).empty ());
  const auto hover = _move (canvas, p.x + 3, p.y - 18);
  input_event (hover);
  check (_pictures (canvas).size () == 1 && browse.hovering () == a);
  input_event (_move (canvas, p.x + 95, p.y - 36));
  check (_pictures (canvas).size () == 1);
  input_event (away);
  check (_pictures (canvas).empty () && !browse.hovering ());
  popup ();
  input_event ("key Down Return");
  input_event (hover);
  check (_pictures (canvas).empty () && !browse.hovering ());
  input_event (away);
  popup ();
  input_event ("key Home");
  input_event ("key Return");
  check (_pictures (canvas).size () == 2);
  check (gtk_window_get_focus (d.window ()) == canvas);

  const auto marker = _move (canvas, q.x + 34, q.y - 41);
  input_event (marker + "click 5");
  check (map.viewport ().zoom == 13 && browse.hovering () == c);
  input_event (marker + "mousedown 1 " + away + "mouseup 1");
  auto moved = original;
  moved.at (c).gps = map.viewport ().unproject (
      { double (initial.width / 2), double (initial.height / 2) });
  check (geo::read_photos (d.store ()) == moved);
  input_event ("key ctrl+z");
  check (geo::read_photos (d.store ()) == original);

  // both frames contain the press. B is visible over A and shares its pin with
  // C
  input_event (_move (canvas, 26, 93) + "click --repeat 3 --delay 90 1");
  const auto overlap = map.viewport ();
  check (overlap.zoom == 10);
  const auto front = overlap.project (*original.at (b).gps);
  const auto back = overlap.project (*original.at (a).gps);
  for (bool group : { false, true })
    {
      const double x = front.x + (group ? 39 : 22), y = front.y - 33;
      check (x > back.x && x < back.x + 128 && y < back.y - 13
             && y > back.y - 98);
      input_event (
          _move (canvas, x, y)
          + (group ? "keydown Shift mousedown 1 keyup Shift " : "mousedown 1 ")
          + away + "mouseup 1");
      moved = original;
      moved.at (b).gps = overlap.unproject (
          { double (overlap.width / 2), double (overlap.height / 2) });
      if (group)
        moved.at (c).gps = moved.at (b).gps;
      check (geo::read_photos (d.store ()) == moved);
      input_event ("key ctrl+z");
      check (geo::read_photos (d.store ()) == original);
    }
  input_event (_move (canvas, 56, 93) + "click --repeat 3 --delay 90 1");
  check (map.viewport ().zoom == 13);

  browse_query filter;
  filter.rules.push_back ({ collection_test{ collection_property::filename,
                                             comparison::equal, "0.ppm" } });
  d.filter (filter);
  settle ();
  check (browse.size () == 1 && _pictures (canvas).size () == 2);
  input_event ("key ctrl+s");
  check (_pictures (canvas).size () == 1);
  input_event ("key ctrl+s");
  check (_pictures (canvas).size () == 2);
  input_event (marker + "mousedown 1 " + away + "mouseup 1");
  moved = original;
  moved.at (b).gps = map.viewport ().unproject (
      { double (initial.width / 2), double (initial.height / 2) });
  check (geo::read_photos (d.store ()) == moved);
  input_event ("key ctrl+z");
  check (geo::read_photos (d.store ()) == original);
  const auto selected = browse.selection ();
  send (marker + "click --repeat 2 --delay 110 1");
  wait ([&] { return d.editor () && !d.busy () && d.editor ()->current (); });
  check (d.editor ()->current ()->document.version ().id == b
         && browse.filename (b) == "1.ppm" && browse.selection () == selected);
  check (d.show ("map"));
  wait ([&] { return d.view () == "map" && !d.busy (); });
  auto &reentered = map_view::current (d);
  auto *next = reentered.canvas ();
  gtk_test_widget_wait_for_draw (next);
  wait ([&] { return !d.busy (); });
  check (reentered.viewport ().zoom == 15 && _pictures (next).size () == 1);
  check (d.run ("map/markers"));
  run_for (.1);
  send ("key Down Return");
  run_for (.1);
  check (_pictures (next).empty ());
  check (d.show ("lighttable"));
  wait ([&] { return !d.busy (); });
  check (d.settings ().text ("plugins/map", "images_thumbnail") == "count");
  check (d.show ("map"));
  auto &remembered = map_view::current (d);
  gtk_test_widget_wait_for_draw (remembered.canvas ());
  wait ([&] { return !d.busy (); });
  check (_pictures (remembered.canvas ()).empty ());
  remembered.reset_settings ();
  wait ([&] { return !d.busy (); });
  check (_pictures (remembered.canvas ()).size () == 1);
  filter.rules = { { collection_test{ collection_property::filename,
                                      comparison::equal, "absent.ppm" } } };
  d.filter (filter);
  remembered.center (b);
  wait ([&] { return !d.busy (); });
  check (!browse.size () && !browse.anchor () && browse.selection ().empty ());
  check (_pictures (remembered.canvas ()).size () == 1);
  check (d.run ("map/markers"));
  check (d.show ("lighttable"));
  wait ([&] { return !d.busy (); });
  check (d.show ("map"));
  auto &empty = map_view::current (d);
  gtk_test_widget_wait_for_draw (empty.canvas ());
  wait ([&] { return !d.busy (); });
  check (_pictures (empty.canvas ()).size () == 1);
  const auto last = empty.viewport ();
  check (last.zoom == 15 && last.center == *original.at (b).gps);
  send (_move (empty.canvas (), last.width / 2 + 35, last.height / 2 - 44)
        + "click --repeat 2 --delay 120 1");
  wait ([&] { return d.editor () && !d.busy () && d.editor ()->current (); });
  check (d.editor ()->current ()->document.version ().id == b
         && browse.filename (b) == "1.ppm");
  check (browse.selection ().empty () && !browse.size ());
  check (d.show ("lighttable"));
  wait ([&] { return d.view () == "lighttable" && !d.busy (); });
}
