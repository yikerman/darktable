/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/views/map.hpp"

#include <cmath>
#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_field (GtkWidget *panel, const char *name)
{
  auto *label = find (
      panel,
      [name] (GtkWidget *widget)
        {
          return GTK_IS_LABEL (widget)
                 && !g_strcmp0 (name, gtk_label_get_text (GTK_LABEL (widget)));
        });
  check (label);
  return gtk_label_get_mnemonic_widget (GTK_LABEL (label));
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.mapareas", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  auto &store = d.store ();
  auto &browse = d.browse ();
  std::vector<photo_import> input;
  for (int n = 0; n < 4; ++n)
    {
      const auto file = paths.output / std::format ("{}.ppm", n);
      std::ofstream (file, std::ios::binary)
          << "P6\n60 40\n255\n"
          << std::string (3 * 60 * 40, char ('A' + n));
      input.push_back (prepare_import (file));
      if (n < 3)
        input.back ().metadata["gps"] = n ? "51.54,-0.08" : "51.5,-0.16";
    }
  const auto ids = import_photos (store, d.events (), input);
  const auto a = ids[0], b = ids[1], c = ids[2];
  const auto alpha
      = geo::save_region (store, d.events (),
                          { "alpha",
                            geo::shape::rectangle,
                            { { 51.49, -.18 }, { 51.51, -.14 } } });
  const auto beta = geo::save_region (
      store, d.events (),
      { "beta", geo::shape::ellipse, { { 51.53, -.1 }, { 51.55, -.06 } } });
  const auto coast = geo::save_region (store, d.events (),
                                       { "coast",
                                         geo::shape::polygon,
                                         { { 51.53, -.1 },
                                           { 51.56, -.09 },
                                           { 51.55, -.06 },
                                           { 51.53, -.06 } } });
  wait ([&] { return !d.busy () && browse.size () == 4; });
  const auto original = geo::read_photos (store);
  auto *window = GTK_WIDGET (d.window ());
  const int scale = gtk_widget_get_scale_factor (window);
  send (std::format ("windowsize %1 {} {}", 1440 * scale, 960 * scale));
  wait ([&] { return gtk_widget_get_height (window) == 960; });
  browse.select (selection_set::all);
  check (d.show ("map"));
  auto &map = map_view::current (d);
  auto *canvas = map.canvas ();
  check (d.panels ().reveal ("map_locations"));
  auto *panel = map.locations_panel ();
  auto *regions = GTK_DROP_DOWN (_field (panel, "saved locations"));
  auto *mode = GTK_DROP_DOWN (_field (panel, "drag or click"));
  auto *name = GTK_EDITABLE (_field (panel, "location name"));
  auto current
      = [&] { return std::string_view (gtk_editable_get_text (name)); };
  auto row = [&] (unsigned i)
    {
      return std::string_view (gtk_string_list_get_string (
          GTK_STRING_LIST (gtk_drop_down_get_model (regions)), i));
    };
  auto choose = [&] (unsigned i) { gtk_drop_down_set_selected (regions, i); };
  auto settle = [&]
    {
      gtk_test_widget_wait_for_draw (canvas);
      wait ([&] { return !d.busy (); });
    };
  auto act = [&] (const std::string &sequence)
    {
      send (sequence);
      run_for (.08);
      settle ();
    };
  auto move = [&] (geo::screen_point p)
    {
      const graphene_point_t local{ float (p.x), float (p.y) };
      graphene_point_t at;
      check (gtk_widget_compute_point (canvas, window, &local, &at));
      return std::format ("mousemove --window %1 {} {} ",
                          std::lround (at.x * scale),
                          std::lround (at.y * scale));
    };
  settle ();
  const auto view = map.viewport ();
  const auto west = view.project (*original.at (a).gps);
  const auto east = view.project (*original.at (b).gps);
  const auto over_a = move ({ west.x + 31, west.y - 40 });
  const auto over_b = move ({ east.x + 34, east.y - 36 });
  const auto drop = move (west);
  const auto blank = move ({ east.x - 43, east.y + 20 });
  const auto center = move ({ view.width / 2., view.height / 2. });
  auto photos = [&] { return geo::read_photos (store); };
  auto tags = [&]
    { return count_values (store, {}, collection_property::geotagging); };
  auto area = [&] (std::int64_t id)
    {
      const auto list = geo::regions (store);
      auto it = std::ranges::find (list, id, &geo::saved_region::id);
      check (it != list.end ());
      return it->value;
    };
  auto undo = [&]
    {
      check (d.history ().undo ());
      settle ();
    };
  auto redo = [&]
    {
      check (d.history ().redo ());
      settle ();
    };
  check (gtk_drop_down_get_selected (regions) == 3 && current ().empty ());
  choose (1);
  act ("windowfocus --sync " + over_b + "mousedown 1 " + drop + "mouseup 1");
  check (photos () == original);
  check (geo::photos_within (store, beta.id) == std::vector{ a });
  check (row (1) == "beta (1)" && current () == "beta");
  check (tags ()
         == collection_counts{ { "tagged|alpha", 1 },
                               { "tagged|beta", 1 },
                               { "tagged|coast", 2 },
                               { "not tagged", 1 } });
  const auto moved = area (beta.id);
  check (moved.kind == geo::shape::ellipse && area (alpha.id) == alpha.value);
  undo ();
  check (area (beta.id) == beta.value && row (1) == "beta (2)");
  redo ();
  check (area (beta.id) == moved && photos () == original);
  undo ();

  act (blank + "click 4");
  check (map.viewport ().zoom == view.zoom);
  const auto larger = area (beta.id);
  check (std::abs (larger.vertices.front ().latitude - 51.529) < 1e-8
         && std::abs (larger.vertices.front ().longitude + .102) < 1e-8);
  act (blank + "keydown shift click 5 keyup shift");
  const auto narrower = area (beta.id);
  check (std::abs (narrower.vertices.front ().latitude - 51.529) < 1e-8
         && std::abs (narrower.vertices.front ().longitude + .1) < 1e-8);
  act (blank + "keydown ctrl click 5 keyup ctrl");
  check (std::abs (area (beta.id).vertices.front ().latitude - 51.53) < 1e-8);
  undo ();
  check (area (beta.id) == narrower);
  undo ();
  check (area (beta.id) == larger);
  undo ();
  check (area (beta.id) == beta.value);

  act (over_b + "mousedown 1 " + center + "key Escape mouseup 1");
  act (over_b + "keydown ctrl mousedown 1 " + center + "mouseup 1 keyup ctrl");
  check (area (beta.id) == beta.value && photos () == original);
  act (over_b + "click 5");
  check (browse.hovering () == c && area (beta.id) == beta.value);
  act (over_b + "keydown ctrl mousedown 1 keyup ctrl " + center + "mouseup 1");
  check (photos ().at (c) != original.at (c)
         && photos ().at (b) == original.at (b));
  check (row (1) == "beta (1)" && row (2) == "coast (1)");
  undo ();
  act (over_b + "keydown shift mousedown 1 keyup shift " + center
       + "mouseup 1");
  check (photos ().at (c) == photos ().at (b)
         && photos ().at (b) != original.at (b));
  check (row (1) == "beta" && row (2) == "coast");
  undo ();
  act (over_b + "keydown ctrl+shift mousedown 1 keyup ctrl+shift " + drop
       + "mouseup 1");
  check (area (beta.id) == moved && photos () == original);
  undo ();
  act (blank + "mousedown 1 " + center + "key Escape mouseup 1");
  act (blank + "mousedown 1 " + center + "keydown ctrl mouseup 1 keyup ctrl");
  act (blank + "mousedown 1 " + center);
  choose (0);
  act ("mouseup 1");
  check (area (beta.id) == beta.value && area (alpha.id) == alpha.value);
  check (current () == "alpha" && row (0) == "alpha (1)");
  auto *show = find (
      map.settings_panel (),
      [] (GtkWidget *w)
        {
          if (!GTK_IS_CHECK_BUTTON (w))
            return false;
          auto *label = gtk_check_button_get_child (GTK_CHECK_BUTTON (w));
          return GTK_IS_LABEL (label)
                 && std::string_view (gtk_label_get_text (GTK_LABEL (label)))
                        == "show all locations";
        });
  check (show);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (show), true);
  act (over_b + "mousedown 1 " + center + "mouseup 1");
  check (current () == "beta" && area (beta.id) == beta.value
         && photos () == original);
  act (over_a + "keydown shift click 1 keyup shift");
  check (current () == "alpha");
  gtk_check_button_set_active (GTK_CHECK_BUTTON (show), false);
  choose (2);
  act (over_b + "mousedown 1 " + center + "mouseup 1");
  check (area (coast.id) == coast.value
         && photos ().at (b) != original.at (b));
  undo ();
  choose (1);
  gtk_drop_down_set_selected (mode, 2);
  act (over_a + "mousedown 1 " + center + "mouseup 1");
  gtk_editable_set_text (name, "stale");
  map.refresh ();
  check (current () == "stale");
  choose (0);
  click (panel, "update");
  check (area (alpha.id) == alpha.value && current () == "alpha");
  choose (1);
  click (panel, "select within");
  check (browse.selection () == std::set{ b, c });
  gtk_editable_set_text (name, "wharf");
  click (panel, "update");
  check (current () == "wharf" && row (2) == "wharf (2)"
         && area (beta.id).name == "wharf");
  check (tags ().at ("tagged|wharf") == 2
         && !tags ().contains ("tagged|beta"));
  undo ();
  check (current () == "beta" && row (1) == "beta (2)");
  redo ();
  check (current () == "wharf");
  click (panel, "filter");
  wait ([&] { return browse.size () == 2; });
  check (browse.position (b) && browse.position (c) && row (0) == "alpha (1)");
  click (panel, "delete");
  auto answer = [&] (const char *button)
    {
      auto *windows = gtk_window_get_toplevels ();
      for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
        {
          g_autoptr (GtkWindow) dialog
              = GTK_WINDOW (g_list_model_get_item (windows, i));
          if (gtk_window_get_transient_for (dialog) == d.window ())
            {
              click (GTK_WIDGET (dialog), button);
              return;
            }
        }
      g_error ("missing delete confirmation");
    };
  answer ("cancel");
  check (geo::regions (store).size () == 3);
  click (panel, "delete");
  choose (0);
  answer ("delete");
  settle ();
  check (geo::regions (store).size () == 2 && area (alpha.id) == alpha.value
         && area (coast.id) == coast.value && current () == "alpha");
  check (browse.filter ().region == beta.id && browse.size () == 0);
  check (!tags ().contains ("tagged|wharf"));
  undo ();
  check (browse.size () == 2 && current () == "alpha");
  choose (2);
  redo ();
  check (browse.size () == 0 && current ().empty ());
  check (gtk_drop_down_get_selected (regions) == 2
         && row (2) == "no location");
  choose (0);
  click (panel, "filter");
  check (browse.size () == 1 && browse.position (a));
  click (panel, "filter");
  check (browse.size () == 4);
  click (panel, "new location");
  check (current () == "new location");
  act ("windowfocus --sync key Escape");
  check (current ().empty ());
  click (panel, "create");
  check (geo::regions (store).size () == 2 && current ().empty ());
  gtk_drop_down_set_selected (mode, 2);
  click (panel, "new location");
  act ("type dock");
  act ("key Return");
  check (current () == "dock" && gtk_drop_down_get_selected (mode) == 0);
  check (geo::regions (store).back ().value.kind == geo::shape::rectangle);
  check (photos () == original);
}
