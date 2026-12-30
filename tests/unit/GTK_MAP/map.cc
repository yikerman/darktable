/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/map.hpp"
#include "session/map_tiles.hpp"
#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/geotagging.hpp"

#include <atomic>
#include <cmath>
#include <fstream>
#include <source_location>

using namespace dt;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("map check failed at line %u", at.line ());
}

static void
_wait (auto test, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 4 * G_TIME_SPAN_SECOND;
  while (!test () && g_get_monotonic_time () < end)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  _check (test (), at);
}

static void
_send (const std::string &sequence)
{
  int status;
  auto command
      = "xdotool search --onlyvisible --name ^dt-map$ windowfocus --sync "
        + sequence;
  _check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                     &status, nullptr)
          && status == 0);
}

static GtkWidget *
_button (GtkWidget *parent, std::string_view name)
{
  if (GTK_IS_BUTTON (parent))
    if (auto *label = gtk_button_get_label (GTK_BUTTON (parent));
        label && label == name)
      return parent;
  for (auto *w = gtk_widget_get_first_child (parent); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *child = _button (w, name))
      return child;
  return nullptr;
}

static GtkCheckButton *
_option (GtkWidget *parent, std::string_view name)
{
  if (GTK_IS_CHECK_BUTTON (parent))
    {
      auto *toggle = GTK_CHECK_BUTTON (parent);
      auto *label = gtk_check_button_get_child (toggle);
      if (GTK_IS_LABEL (label)
          && gtk_label_get_text (GTK_LABEL (label)) == name)
        return toggle;
      if (const auto *tip = gtk_widget_get_tooltip_text (parent);
          tip && tip == name)
        return toggle;
    }
  for (auto *w = gtk_widget_get_first_child (parent); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *child = _option (w, name))
      return child;
  return nullptr;
}

static GtkWidget *
_field (GtkWidget *parent, std::string_view name)
{
  if (GTK_IS_LABEL (parent) && gtk_label_get_text (GTK_LABEL (parent)) == name)
    return gtk_label_get_mnemonic_widget (GTK_LABEL (parent));
  for (auto *w = gtk_widget_get_first_child (parent); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *field = _field (w, name))
      return field;
  return nullptr;
}

static void
_tiles (const std::filesystem::path &dir, const geo::viewport &view, bool red)
{
  auto *image = cairo_image_surface_create (CAIRO_FORMAT_RGB24, 256, 256);
  auto *cr = cairo_create (image);
  cairo_set_source_rgb (cr, red, !red, 0.);
  cairo_paint (cr);
  cairo_destroy (cr);
  for (const auto &t : view.tiles ())
    {
      const auto id = t.id;
      const auto folder
          = dir / std::to_string (id.zoom) / std::to_string (id.x);
      std::filesystem::create_directories (folder);
      const auto path = folder / (std::to_string (id.y) + ".png");
      _check (cairo_surface_write_to_png (image, path.c_str ())
              == CAIRO_STATUS_SUCCESS);
    }
  cairo_surface_destroy (image);
}

static void
_green (GtkWidget *canvas)
{
  gtk_test_widget_wait_for_draw (canvas);
  auto *paintable = gtk_widget_paintable_new (canvas);
  auto *snapshot = gtk_snapshot_new ();
  const int width = gtk_widget_get_width (canvas),
            height = gtk_widget_get_height (canvas);
  gdk_paintable_snapshot (paintable, snapshot, width, height);
  auto *node = gtk_snapshot_free_to_node (snapshot);
  _check (node);
  auto *image
      = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, width, height);
  auto *cr = cairo_create (image);
  gsk_render_node_draw (node, cr);
  cairo_destroy (cr);
  cairo_surface_flush (image);
  const auto *row = cairo_image_surface_get_data (image)
                    + 140 * cairo_image_surface_get_stride (image);
  _check (reinterpret_cast<const std::uint32_t *> (row)[48] == 0xff00ff00);
  cairo_surface_destroy (image);
  gsk_render_node_unref (node);
  g_object_unref (paintable);
}

static bool
_marker (GtkWidget *canvas)
{
  auto *snapshot = gtk_snapshot_new ();
  GTK_WIDGET_GET_CLASS (canvas)->snapshot (canvas, snapshot);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  _check (node && gsk_render_node_get_node_type (node) == GSK_CONTAINER_NODE);
  // the offline grid has no tile textures
  for (guint i = 0; i < gsk_container_node_get_n_children (node); ++i)
    {
      auto *child = gsk_container_node_get_child (node, i);
      if (gsk_render_node_get_node_type (child) == GSK_TEXTURE_NODE)
        {
          graphene_rect_t bounds;
          gsk_render_node_get_bounds (child, &bounds);
          _check (bounds.size.width == 128 && bounds.size.height == 76);
          return true;
        }
    }
  return false;
}

int
main ()
{
  cases::profile home;
  gtk_init ();
  catalog_store store (home.database);
  edit_events events;
  const auto a = home.home / "south.tif", b = home.home / "west.tif";
  cases::write_chart (a);
  cases::write_chart (b, 3);
  auto first = prepare_import (a), second = prepare_import (b);
  first.metadata["gps"] = "0,15";
  second.metadata["gps"] = "0,16";
  first.initial.metadata.erase ("capture_time");
  first.metadata["capture_time"] = "2020-08-09T08:00:05Z";
  const auto ids = import_photos (store, events, std::array{ first, second });
  browse_session browse;
  browse.refresh (store);
  work_queue workers;
  std::atomic<int> markers = 0;
  auto loader = [&] (const browse_page &row, int size, std::stop_token stop)
    {
      if (size == 128 && row.cell (0).id == ids[0])
        ++markers;
      auto reader = catalog_store::read_only (home.database);
      auto ticket
          = capture_thumbnail (reader, row, 0, thumbnail_kind::edited, size,
                               bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                              DT_INTENT_PERCEPTUAL, 0, 203 }));
      return render_thumbnail (std::move (ticket), stop);
    };
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_default_size (window, 600, 420);
  gtk_window_set_title (window, "dt-map");
  gtk_window_set_decorated (window, false);
  const auto gpx = home.home / "track.gpx";
  std::ofstream (gpx) << R"(<gpx><trk><trkseg>
    <trkpt lat="0" lon="3"><time>2020-08-09T08:00:00Z</time></trkpt>
    <trkpt lat="0" lon="5"><time>2020-08-09T08:00:10Z</time></trkpt>
    </trkseg></trk></gpx>)";

  {
    catalog_history history (store, events);
    settings_store settings (home.home / "settings.ini");
    geotagging panel (store, events, browse, workers, history, settings);
    map_view map (store, events, browse, workers, loader, history, panel,
                  settings);
    auto *canvas = map.canvas ();
    auto *locations = map.locations_panel ();
    auto *controls = map.settings_panel ();
    gtk_window_set_child (window, map.widget ());
    gtk_window_present (window);
    gtk_test_widget_wait_for_draw (canvas);
    _wait (
        [&]
          {
            return !map.busy ()
                   && map.viewport ().width == gtk_widget_get_width (canvas);
          });
    for (const auto *name :
         { "only show current collection", "show all locations",
           "allow online maps and place searches" })
      {
        auto *toggle = _option (controls, name);
        _check (toggle && !gtk_check_button_get_active (toggle));
      }
    const int scale = gtk_widget_get_scale_factor (canvas);
    auto move = [&] (int x, int y)
      {
        graphene_point_t local{ float (x), float (y) }, target;
        _check (gtk_widget_compute_point (canvas, GTK_WIDGET (window), &local,
                                          &target));
        return "mousemove --window %1 "
               + std::to_string (int (target.x * scale)) + " "
               + std::to_string (int (target.y * scale));
      };
    const auto original = geo::read_photos (store);
    const auto before = map.viewport ();
    auto pixel = before.project (*original.at (ids[0]).gps);
    _check (_marker (canvas));
    browse.select ({ browse.generation (), ids[1] });
    _send (move (int (pixel.x) + 8, int (pixel.y) - 49) + " click 1");
    gtk_test_widget_wait_for_draw (canvas);
    _check (!history.can_undo () && browse.selection () == std::set{ ids[1] });
    browse.select ({ browse.generation (), ids[0] });
    _send (move (int (pixel.x) + 2, int (pixel.y) - 5) + " mousedown 1 "
           + move (int (pixel.x) + 31, int (pixel.y) + 6) + " mouseup 1");
    _wait ([&] { return map.viewport ().center != before.center; });
    const auto after = map.viewport ();
    _check (
        std::abs (after.project (*original.at (ids[0]).gps).x - pixel.x - 29)
        < 1e-6);
    _send (move (137, 49) + " click 4");
    _wait ([&] { return map.viewport ().zoom == before.zoom + 1; });
    const auto zoomed = map.viewport ();
    const auto fixed = zoomed.project (after.unproject ({ 137, 49 }));
    _check (std::abs (fixed.x - 137) < 1e-6 && std::abs (fixed.y - 49) < 1e-6);
    const auto centered = zoomed.project (zoomed.center);
    gtk_window_set_default_size (window, 630, 450);
    _wait (
        [&]
          {
            const auto resized = map.viewport ();
            return resized.width > zoomed.width
                   && resized.height > zoomed.height
                   && resized.width == gtk_widget_get_width (canvas)
                   && resized.height == gtk_widget_get_height (canvas);
          });
    const auto resized = map.viewport ();
    const auto shifted = resized.project (zoomed.center);
    _check (resized.center == zoomed.center && resized.zoom == zoomed.zoom
            && shifted.x - centered.x == (resized.width - zoomed.width) * .5
            && shifted.y - centered.y
                   == (resized.height - zoomed.height) * .5);
    _check (geo::read_photos (store) == original);

    auto click = [&] (const char *name)
      {
        auto *control = _button (controls, name);
        if (!control)
          control = _button (locations, name);
        _check (control);
        g_signal_emit_by_name (control, "clicked");
      };
    click ("fit selection");
    _wait ([&] { return !map.busy (); });
    pixel = map.viewport ().project (*original.at (ids[0]).gps);
    const auto start = move (int (pixel.x) + 8, int (pixel.y) - 51);
    const auto end = move (155, 164);
    browse.select ({ browse.generation (), ids[1] });
    _send (move (int (pixel.x) + 39, int (pixel.y) - 33)
           + " keydown shift click 1 keyup shift");
    gtk_test_widget_wait_for_draw (canvas);
    _check (browse.selection () == std::set{ ids[1] });
    browse.select (selection_set::all);
    _send (start + " mousedown 1 " + end + " key Escape mouseup 1");
    gtk_test_widget_wait_for_draw (canvas);
    _send (move (int (pixel.x) + 48, int (pixel.y) - 33) + " mousedown 1 "
           + end);
    gtk_test_widget_wait_for_draw (canvas);
    browse.refresh (store);
    _send ("mouseup 1");
    gtk_test_widget_wait_for_draw (canvas);
    _check (!history.can_undo () && geo::read_photos (store) == original);

    _wait ([&] { return !map.busy (); });
    const auto where = map.viewport ().unproject ({ 155, 164 });
    _send (start + " mousedown 1 " + end + " mouseup 1");
    _wait ([&] { return history.can_undo (); });
    const auto placed = geo::read_photos (store);
    _check (placed.at (ids[1]) == original.at (ids[1]));
    _check (placed.at (ids[0]).gps == where);
    _check (browse.selection ().size () == 2);
    click ("undo");
    _check (geo::read_photos (store) == original);
    _check (history.redo () && geo::read_photos (store) == placed);
    click ("undo");
    _wait ([&] { return !map.busy (); });
    _send (start + " mousedown 1 " + end
           + " keydown ctrl mouseup 1 keyup ctrl");
    gtk_test_widget_wait_for_draw (canvas);
    _check (!history.can_undo () && geo::read_photos (store) == original);

    auto *mode = GTK_DROP_DOWN (_field (locations, "drag or click"));
    gtk_drop_down_set_selected (mode, 1);
    _send (end + " click 1");
    _wait ([&] { return history.can_undo (); });
    const auto grouped = geo::read_photos (store);
    for (auto id : ids)
      _check (grouped.at (id).gps == where);
    gtk_drop_down_set_selected (mode, 0);
    auto drag_group = [&] (const std::string &press, bool both)
      {
        _wait ([&] { return !map.busy (); });
        _send (move (175, 136) + " " + press + " " + start + " mouseup 1");
        gtk_test_widget_wait_for_draw (canvas);
        const auto moved = geo::read_photos (store);
        _check (moved.at (ids[0]).gps != where);
        _check (moved.at (ids[1]).gps
                == (both ? moved.at (ids[0]).gps : where));
        click ("undo");
        _check (geo::read_photos (store) == grouped);
      };
    browse.select ({ browse.generation (), ids[1] });
    drag_group ("mousedown 1", false);
    browse.select ({ browse.generation (), ids[0] });
    drag_group ("keydown ctrl+shift mousedown 1 keyup ctrl+shift", false);
    drag_group ("keydown shift mousedown 1 keyup shift", true);
    click ("undo");
    _check (geo::read_photos (store) == original);

    gtk_drop_down_set_selected (mode, 2);
    gtk_editable_set_text (GTK_EDITABLE (_field (locations, "location name")),
                           "home");
    const auto corner = move (resized.width - 30, resized.height - 30);
    _send (move (98, 57) + " mousedown 1 " + corner + " key Escape mouseup 1");
    gtk_test_widget_wait_for_draw (canvas);
    click ("create");
    _check (geo::regions (store).empty ());
    _send (move (98, 57) + " mousedown 1 " + corner + " mouseup 1");
    gtk_test_widget_wait_for_draw (canvas);
    click ("create");
    _check (geo::regions (store).size () == 1);
    _check (geo::photos_within (store, geo::regions (store).front ().id)
            == std::vector{ ids[0] });
    auto *regions = GTK_DROP_DOWN (_field (locations, "saved locations"));
    _check (gtk_drop_down_get_selected (regions) == 0);
    click ("clear drawing");
    _check (gtk_drop_down_get_selected (regions) == 1);
    map.refresh ();
    _check (gtk_drop_down_get_selected (regions) == 1);
    gtk_drop_down_set_selected (mode, 0);
    auto *style = GTK_DROP_DOWN (_field (controls, "thumbnail display"));
    _wait ([&] { return !map.busy (); });
    _check (gtk_drop_down_get_selected (style) == 0);
    gtk_drop_down_set_selected (style, 2);
    _check (!_marker (canvas));
    markers = 0;
    gtk_drop_down_set_selected (style, 0);
    _wait ([&] { return !map.busy (); });
    _check (markers == 1 && _marker (canvas));
    // a different photograph can still be current in the same collection
    const auto other = browse.page (*browse.position (ids[1]), 1);
    map.set_loader ([=] (const browse_page &, int size, std::stop_token stop)
                      { return loader (other, size, stop); });
    _wait ([&] { return !map.busy (); });
    _check (!_marker (canvas));
    map.set_loader (loader);
    _wait ([&] { return !map.busy (); });
    _check (markers == 2 && _marker (canvas));

    // a completed frame from the preceding monitor cannot repopulate a hidden
    // marker
    std::promise<void> ready, publish;
    auto rendered = ready.get_future ();
    auto hold = publish.get_future ().share ();
    map.set_loader (
        [&] (const browse_page &row, int size, std::stop_token)
          {
            auto photo = loader (row, size, {});
            ready.set_value ();
            hold.wait ();
            return photo;
          });
    _wait (
        [&]
          {
            return rendered.wait_for (std::chrono::seconds (0))
                   == std::future_status::ready;
          });
    gtk_drop_down_set_selected (style, 2);
    map.set_loader (loader);
    publish.set_value ();
    auto fence = workers.submit ([] (std::stop_token) {});
    fence->get ();
    gtk_test_widget_wait_for_draw (canvas);
    _check (!map.busy () && !_marker (canvas));

    const auto red = home.home / "red", green = home.home / "green";
    _tiles (red, map.viewport (), true);
    _tiles (green, map.viewport (), false);
    std::promise<void> release;
    auto gate = release.get_future ().share ();
    auto waiting = workers.submit ([gate] (std::stop_token) { gate.wait (); });
    map.local_tiles (red);
    map.local_tiles (green);
    _check (map.busy ());
    release.set_value ();
    waiting->get ();
    _wait ([&] { return !map.busy (); });
    _green (canvas);
    click ("offline grid");
    _check (browse.selection () == std::set{ ids[0] });
    panel.refresh ();
    map.load_track (gpx);
    _wait ([&] { return !map.busy (); });
    _check (panel.preview ().empty ());
    auto *all = _option (panel.widget (), "select all track segments");
    _check (all);
    gtk_check_button_set_active (all, true);
    _check (panel.preview ().contains (ids[0]));
    browse.select ({ browse.generation (), ids[1] });
    panel.refresh ();
    _check (panel.preview ().empty ());
    browse.select ({ browse.generation (), ids[0] });
    panel.refresh ();
    _check (panel.preview ().contains (ids[0]));
    _check (geo::read_photos (store) == original);
    g_signal_emit_by_name (_button (panel.widget (), "apply geo-location"),
                           "clicked");
    const auto matched = geo::read_photos (store);
    _check (std::abs (matched.at (ids[0]).gps.value ().longitude - 4) < 1e-8
            && matched.at (ids[1]) == original.at (ids[1]));
    click ("undo");
    _check (geo::read_photos (store) == original);

    std::promise<void> resume;
    auto signal = resume.get_future ().share ();
    auto queued
        = workers.submit ([signal] (std::stop_token) { signal.wait (); });
    click ("fit selection");
    gtk_drop_down_set_selected (style, 0);
    _check (map.busy ());
    map.load_track (gpx);
    _check (map.busy ());
    gtk_window_set_child (window, nullptr);
    resume.set_value ();
    queued->get ();
    _wait ([&] { return !map.busy (); });
  }
  workers.drain ();
  gtk_window_destroy (window);
}
