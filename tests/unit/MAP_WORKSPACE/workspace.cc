/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/map_regions.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include <cmath>
#include <format>

using namespace dt;
using namespace dt::cases;

static std::string
_move (GtkWidget *widget, int dx = 0, int dy = 0)
{
  auto *window = GTK_WIDGET (gtk_widget_get_root (widget));
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (widget, window, &bounds));
  const int scale = gtk_widget_get_scale_factor (widget);
  return std::format (
      "mousemove --window %1 {} {} ",
      int ((bounds.origin.x + bounds.size.width / 2 + dx) * scale),
      int ((bounds.origin.y + bounds.size.height / 2 + dy) * scale));
}

static GtkWidget *
_workspace (desk &d)
{
  auto *window = GTK_WIDGET (d.window ());
  wait (
      [&]
        { return d.table () && !d.busy () && !d.table ()->rows ().empty (); });
  gtk_test_widget_wait_for_draw (window);
  int tables = 0;
  std::vector<GtkWidget *> canvases;
  find (window,
        [&] (GtkWidget *w)
          {
            if (gtk_widget_has_css_class (w, "thumbnails"))
              ++tables;
            if (GTK_IS_DRAWING_AREA (w))
              {
                g_autofree char *mismatch
                    = gtk_test_accessible_check_property (
                        GTK_ACCESSIBLE (w), GTK_ACCESSIBLE_PROPERTY_LABEL,
                        "photo map");
                if (!mismatch)
                  canvases.push_back (w);
              }
            return false;
          });
  check (tables == 1 && canvases.size () == 1);
  auto *canvas = canvases.front ();
  gtk_test_accessible_assert_property (
      canvas, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
      "drag to pan, scroll to zoom, drop photographs or a GPX file");
  auto *strip = d.panels ().widget ("filmstrip");
  check (strip && gtk_widget_is_ancestor (d.table ()->widget (), strip));
  check (gtk_window_get_focus (d.window ()) == canvas);
  auto bounds = [&] (const char *name)
    {
      auto *bar
          = find (window, [name] (GtkWidget *w)
                    { return !g_strcmp0 (gtk_widget_get_name (w), name); });
      graphene_rect_t area;
      check (bar && gtk_widget_compute_bounds (bar, canvas, &area));
      return area;
    };
  const auto top = bounds ("header-toolbar"),
             bottom = bounds ("footer-toolbar");
  check (std::lround (top.origin.x) == 0
         && std::lround (top.origin.x + top.size.width)
                == gtk_widget_get_width (canvas)
         && std::lround (top.origin.y + top.size.height) == 0
         && std::lround (bottom.origin.y) == gtk_widget_get_height (canvas));
  std::vector<std::string_view> right;
  for (const auto &entry : d.panels ().entries ())
    if (entry.spec->side == panel_side::right && entry.shown)
      {
        check (!entry.expanded && !d.panels ().widget (entry.spec->name));
        right.emplace_back (entry.spec->label);
      }
  check (right
         == std::vector<std::string_view>{ "find location", "locations",
                                           "map settings", "tagging",
                                           "geotagging" });
  return canvas;
}

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.mapworkspace", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  std::vector<photo_import> input;
  for (int n = 0; n < 3; ++n)
    {
      const auto file = paths.output / std::format ("{}.tif", n);
      write_chart (file, n + 1);
      input.push_back (prepare_import (file));
      input.back ().metadata["gps"] = n ? "0,1" : "0,-1";
    }
  geo::photographs expected;
  {
    cases::desktop d (app, paths.database);
    auto &browse = d.browse ();
    auto photos = [&] { return geo::read_photos (d.store ()); };
    const auto ids = import_photos (d.store (), d.events (), input);
    wait ([&] { return !d.busy () && browse.size () == 3; });
    const auto original = photos ();
    const auto a = ids[0], b = ids[1], c = ids[2];
    check (browse.select ({ browse.generation (), a }));
    check (d.show ("map"));
    auto *canvas = _workspace (d);
    auto *strip = d.panels ().widget ("filmstrip");
    auto click_photo = [&] (version_id id, const char *gesture)
      {
        auto *picture = GTK_WIDGET (d.table ()->picture (id));
        check (picture);
        gtk_test_widget_wait_for_draw (picture);
        send ("windowfocus --sync " + _move (picture) + gesture);
        run_for (.08);
        check (d.view () == "map");
      };
    auto *initial = GTK_WIDGET (d.table ()->picture (b));
    check (initial);
    const auto prior = _move (initial);
    click_photo (b, "click 1");
    check (_move (GTK_WIDGET (d.table ()->picture (b))) == prior);
    check (browse.selection () == std::set{ b });
    click_photo (a, "keydown Ctrl click 1 keyup Ctrl");
    check (browse.selection () == std::set{ a, b });
    click_photo (c, "keydown Shift click 1 keyup Shift");
    check (browse.selection () == std::set{ a, b, c });
    // only the ordinary click on B centers the map. C shares its position
    auto drag = [&] (const std::string &press, const std::string &release)
      {
        wait ([&] { return !d.busy (); });
        send (_move (canvas, 27, -38) + press);
        run_for (.06);
        send (_move (strip));
        run_for (.06);
        send (release);
        run_for (.08);
      };
    drag ("mousedown 1", "key Escape mouseup 1");
    drag ("mousedown 1", "keydown Ctrl mouseup 1 keyup Ctrl");
    send (_move (canvas, 27, -38) + "mousedown 1 " + _move (strip));
    gtk_test_widget_wait_for_draw (canvas);
    d.filter ({});
    send ("mouseup 1");
    wait ([&] { return !d.busy (); });
    check (photos () == original && !d.history ().can_undo ());

    auto place = [&] (bool stale)
      {
        const auto step = [] (const std::string &input, double pause = .09)
          {
            send (input);
            run_for (pause);
          };
        auto *picture = GTK_WIDGET (d.table ()->picture (a));
        check (picture);
        step (_move (picture));
        step ("mousedown 1");
        step (_move (picture, 28), .18);
        step (_move (canvas, -34, -20));
        step (_move (canvas, -21, -20));
        if (stale)
          d.filter ({});
        step (_move (canvas, -15, -20));
        step ("mouseup 1", .15);
      };
    place (true);
    check (photos () == original && !d.history ().can_undo ());
    place (false);
    wait ([&] { return d.history ().can_undo (); });
    const auto moved = photos ();
    const auto point = moved.at (a).gps;
    check (point && point->latitude > 0 && point->longitude > -1
           && point->longitude < 1 && moved.at (b).gps == point
           && moved.at (c).gps == point);
    check (d.history ().undo () && photos () == original);
    wait ([&] { return !d.busy (); });
    drag ("mousedown 1", "mouseup 1");
    expected = original;
    expected.at (b).gps.reset ();
    check (photos () == expected && d.history ().undo ()
           && photos () == original);
    check (d.history ().redo () && photos () == expected
           && d.history ().undo ());
    wait ([&] { return !d.busy (); });
    drag ("keydown Shift mousedown 1 keyup Shift", "mouseup 1");
    expected.at (c).gps.reset ();
    check (photos () == expected && d.history ().undo ()
           && photos () == original);
    check (d.history ().redo () && photos () == expected);
    check (browse.selection () == std::set{ a, b, c });
    check (d.show ("lighttable"));
    wait ([&] { return !d.busy (); });
    d.settings ().set_text ("layout/map", "right_width", "220");
    check (d.show ("map"));
    send (_move (_workspace (d)));
    for (const auto *name : { "location", "map_locations", "map_settings" })
      {
        if (name == std::string_view ("map_locations"))
          {
            auto *header = button (GTK_WIDGET (d.window ()), "locations");
            check (header && gtk_widget_grab_focus (header));
            send ("windowfocus --sync key space");
            wait ([&] { return d.panels ().widget (name); });
          }
        else
          check (d.panels ().reveal (name));
        auto *panel = d.panels ().widget (name);
        wait (
            [&]
              {
                return gtk_revealer_get_child_revealed (
                    GTK_REVEALER (gtk_widget_get_parent (panel)));
              });
        auto *scroll = GTK_SCROLLED_WINDOW (
            gtk_widget_get_ancestor (panel, GTK_TYPE_SCROLLED_WINDOW));
        auto *width = gtk_scrolled_window_get_hadjustment (scroll);
        check (gtk_adjustment_get_upper (width)
               <= gtk_adjustment_get_page_size (width));
        d.panels ().expand (name, false);
        wait ([&] { return !gtk_widget_get_mapped (panel); });
      }
    check (d.show ("lighttable"));
    wait ([&] { return !d.busy (); });
  }
  auto reopened = catalog_store::read_only (paths.database);
  check (geo::read_photos (reopened) == expected);
}
