/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/location.hpp"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/views/map.hpp"

#include <cmath>
#include <cstring>

using namespace dt;
using namespace dt::cases;

static std::uint32_t
_sample (GtkWidget *canvas, geo::screen_point p)
{
  auto *snapshot = gtk_snapshot_new ();
  GTK_WIDGET_GET_CLASS (canvas)->snapshot (canvas, snapshot);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_RGB24, 1, 1);
  auto *cr = cairo_create (surface);
  cairo_translate (cr, -std::round (p.x), -std::round (p.y));
  gsk_render_node_draw (node, cr);
  cairo_destroy (cr);
  cairo_surface_flush (surface);
  std::uint32_t pixel;
  std::memcpy (&pixel, cairo_image_surface_get_data (surface), sizeof pixel);
  cairo_surface_destroy (surface);
  return pixel;
}

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.maplookup", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  check (d.show ("map") && d.panels ().reveal ("location"));
  auto &map = map_view::current (d);
  auto *canvas = map.canvas ();
  auto panel = map.location_panel ();
  auto *entry
      = find (panel.widget, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  wait (
      [&]
        {
          return gtk_widget_get_mapped (entry) && map.viewport ().width > 100;
        });
  auto &preset = panel.presets;
  const auto type = [&] (const char *s)
    { gtk_editable_set_text (GTK_EDITABLE (entry), s); };
  type ("5, 2, 40");
  gtk_widget_grab_focus (entry);
  gtk_widget_grab_focus (canvas);
  check (!preset.can_store ());
  g_signal_emit_by_name (entry, "activate");
  const auto manual = preset.capture ();
  check (manual == "('5,2,40', '5,2,40', [])" && map.viewport ().zoom == 16);
  panel.reset ();
  check (!preset.can_store () && preset.capture ().empty ());
  type ("no permission");
  g_signal_emit_by_name (entry, "activate");
  check (!map.busy () && !preset.can_store ());
  preset.apply (manual);
  check (map.viewport ().center == geo::point{ 5, 2 }
         && preset.capture () == manual);
  preset.apply ("('lake', '5,2', ['1,1','1,3','3,3','3,1'])");
  check (map.viewport ().center == geo::point{ 2, 2 });
  const auto places = geo::parse_places (R"xml(<searchresults>
    <place lat="5" lon="2" type="city" display_name="route"
      geotext="LINESTRING(-1 0,1 0,1 1,-1 1)" boundingbox="-1,2,-2,2"/>
    <place lat="5" lon="2" type="city" display_name="islands"
      geotext="MULTIPOLYGON(((0 0,1 0,0 1,0 0)),((-1 0,1 0,1 1,-1 1,-1 0)))"/>
    </searchresults>)xml");
  check (places.size () == 2);
  auto *toggle = find (
      map.settings_panel (),
      [] (GtkWidget *w)
        {
          if (!GTK_IS_CHECK_BUTTON (w))
            return false;
          auto *label = gtk_check_button_get_child (GTK_CHECK_BUTTON (w));
          return GTK_IS_LABEL (label)
                 && std::string_view (gtk_label_get_text (GTK_LABEL (label)))
                        == "show search outline";
        });
  check (toggle);
  const auto route = geo::encode_place (places.front ());
  preset.apply (route);
  check (map.viewport ().center == geo::point{ .5, 0 }
         && preset.capture () == route);
  const auto edge = map.viewport ().project ({ 1, 0 });
  const auto left = map.viewport ().project ({ .5, -1 });
  const auto red = _sample (canvas, edge), uncovered = _sample (canvas, left);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (toggle), false);
  check (_sample (canvas, edge) != red && _sample (canvas, left) == uncovered
         && preset.capture () == route);
  map.reset_settings ();
  check (_sample (canvas, edge) == red && preset.capture () == route);
  check (d.panels ().reveal ("map_locations"));
  auto *locations = map.locations_panel ();
  wait ([&] { return button (locations, "create"); });
  click (locations, "create");
  check (geo::regions (d.store ()).empty ());
  const auto polygon = geo::encode_place (places.back ());
  preset.apply (polygon);
  check (map.viewport ().zoom == 8
         && map.viewport ().center == geo::point{ 5, 2 });
  click (locations, "create");
  const auto areas = geo::regions (d.store ());
  check (areas.size () == 1 && areas.front ().value.name == "islands"
         && areas.front ().value.kind == geo::shape::polygon
         && areas.front ().value.vertices == places.back ().outline);
  check (d.history ().undo () && geo::regions (d.store ()).empty ());
  preset.apply (route);
  try
    {
      preset.apply ("('bad','1,0','city','',2,[])");
      check (false);
    }
  catch (const std::invalid_argument &)
    {
    }
  check (preset.capture () == route);
  panel.reset ();
  check (!preset.can_store ()
         && !*gtk_editable_get_text (GTK_EDITABLE (entry)));
  check (d.show ("lighttable"));
  wait ([&] { return !d.busy (); });
}
