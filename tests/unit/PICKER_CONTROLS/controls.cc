/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/PICKER_CONTROLS/widgets.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
void
_split (const std::filesystem::path &file)
{
  const auto target = create_tiff (file);
  auto *t = target.get ();
  TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 640);
  TIFFSetField (t, TIFFTAG_IMAGELENGTH, 480);
  TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
  TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 8);
  TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
  TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
  std::array<std::array<std::uint8_t, 3>, 640> row;
  std::fill_n (row.begin (), 320, std::array<std::uint8_t, 3>{ 56, 80, 104 });
  std::fill_n (row.begin () + 320, 320,
               std::array<std::uint8_t, 3>{ 208, 184, 160 });
  for (int y = 0; y < 480; ++y)
    check (TIFFWriteScanline (t, row.data (), y) >= 0);
}

std::string
_move (GtkWidget *w, double x = .5, double y = .5)
{
  graphene_point_t from{ float (gtk_widget_get_width (w) * x),
                         float (gtk_widget_get_height (w) * y) },
      to;
  check (gtk_widget_compute_point (w, GTK_WIDGET (gtk_widget_get_root (w)),
                                   &from, &to));
  const int scale = gtk_widget_get_scale_factor (w);
  return std::format ("mousemove --window %1 {} {} ", int (scale * to.x),
                      int (scale * to.y));
}

void
_press (GtkWidget *w, int which = 1)
{
  check (gtk_widget_get_mapped (w) && gtk_widget_is_sensitive (w));
  auto *window = GTK_WIDGET (gtk_widget_get_root (w));
  send ("windowraise windowfocus --sync " + _move (w)
        + std::format ("click {}", which));
  gtk_test_widget_wait_for_draw (window);
}

std::vector<std::uint32_t>
_pixels (GtkWidget *widget)
{
  gtk_test_widget_wait_for_draw (widget);
  const int w = gtk_widget_get_width (widget),
            h = gtk_widget_get_height (widget);
  g_autoptr (GdkPaintable) canvas = gtk_widget_paintable_new (widget);
  auto *snapshot = gtk_snapshot_new ();
  gdk_paintable_snapshot (canvas, GDK_SNAPSHOT (snapshot), w, h);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (snapshot);
  check (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, w, h);
  auto *cr = cairo_create (surface);
  gsk_render_node_draw (node, cr);
  cairo_destroy (cr);
  cairo_surface_flush (surface);
  std::vector<std::uint32_t> image (w * h);
  std::memcpy (image.data (), cairo_image_surface_get_data (surface),
               image.size () * 4);
  cairo_surface_destroy (surface);
  return image;
}

void
_peaks (GtkWidget *graph, bool left, bool right,
        std::source_location site = std::source_location::current ())
{
  const int width = gtk_widget_get_width (graph),
            height = gtk_widget_get_height (graph);
  const auto end = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  while (true)
    {
      check (g_get_monotonic_time () < end, site);
      const auto pixels = _pixels (graph);
      const auto red = [&] (int code)
        {
          const int center = width * code / 255;
          for (int y = height / 3; y < height / 2; ++y)
            for (int x = center - 3; x <= center + 3; ++x)
              {
                const auto v = pixels[y * width + x];
                if (((v >> 16) & 255) > ((v >> 8) & 255) + 20)
                  return true;
              }
          return false;
        };
      if (red (56) == left && red (208) == right)
        break;
    }
  g_print ("histogram peaks 56=%d 208=%d\n", left, right);
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.picker-controls", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto file = paths.output / "split.tif";
  _split (file);
  desktop d (app, paths.database, paths.config / "desktop.ini",
             [] (settings_store &prefs)
               {
                 prefs.set_text ("layout", "width", "1280");
                 prefs.set_text ("layout", "height", "940");
               });
  import_files (d, { file });
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (d.browse ().page (0, 1).cell (0).id));
  auto &room = *d.editor ();
  wait ([&] { return !room.busy () && room.current (); });
  check (d.panels ().reveal ("colorpicker"));
  auto *panel = room.color_picker ();
  wait (
      [&]
        {
          return gtk_revealer_get_child_revealed (
              GTK_REVEALER (gtk_widget_get_parent (panel)));
        });
  auto *canvas = room.canvas ();
  auto *mode = GTK_DROP_DOWN (gtk_widget_get_first_child (room.scopes ()));
  gtk_drop_down_set_selected (mode, 2);
  auto *graph = gtk_overlay_get_child (
      GTK_OVERLAY (gtk_widget_get_last_child (room.scopes ())));
  _peaks (graph, true, true);
  auto *arm = picker_widget (panel, "pick color from image");
  auto *add = picker_widget (panel, "add sample");
  auto *marks = sample_marks (panel);
  auto *restrict_scope = GTK_CHECK_BUTTON (
      picker_widget (panel, "restrict scope to selection"));
  auto *small = gtk_widget_get_first_child (gtk_widget_get_parent (add));
  auto *large = picker_widget (panel, "click to (un)hide large color patch");
  auto *value = GTK_LABEL (gtk_widget_get_prev_sibling (add));
  auto *model = GTK_DROP_DOWN (picker_widget (panel, "color model"));
  auto *stat = GTK_DROP_DOWN (picker_widget (panel, "statistic"));
  auto *heading = gtk_widget_get_prev_sibling (gtk_widget_get_parent (panel));
  auto *reset = picker_widget (heading, "reset parameters");
  auto &editor = room.current ()->document.editor;
  const auto initial = editor.current ();
  const auto count = editor.revisions ().size ();
  const auto ready = [&] { return !room.busy () && room.error ().empty (); };
  const auto reading
      = [&] { return std::string_view (gtk_label_get_text (value)); };
  check (!gtk_check_button_get_active (marks)
         && !gtk_check_button_get_active (restrict_scope)
         && !gtk_widget_get_visible (large));
  check (reading () == "0   0   0");
  _press (arm, 3);
  wait ([&] { return gtk_widget_is_sensitive (add); });
  _press (small, 3);
  wait ([&] { return gtk_widget_get_mapped (large); });
  check (gtk_widget_get_height (large) > gtk_widget_get_height (small));
  _press (large, 2);
  wait ([&] { return !gtk_widget_get_visible (large); });
  _press (small);
  wait ([&] { return gtk_widget_get_mapped (large); });
  const auto drag = [&] (double x)
    {
      send (_move (canvas, x, .4) + "mousedown 1 "
            + _move (canvas, x + .08, .6) + "mouseup 1");
      gtk_test_widget_wait_for_draw (canvas);
      wait (ready);
    };
  drag (.25);
  wait ([&] { return reading () == "56   80   104"; });
  check (_pixels (large).front () == _pixels (small).front ());
  _peaks (graph, true, true);
  _press (GTK_WIDGET (restrict_scope));
  _peaks (graph, true, false);
  drag (.62);
  _peaks (graph, false, true);
  check (reading () == "208   184   160");
  for (double zoom : { .5, 8. })
    {
      set_magnification (canvas, { zoom_mode::fixed, zoom });
      wait (
          [&]
            {
              return ready ()
                     && canvas_mapping (canvas)->grid.scale
                            == std::min (1., zoom);
            });
      _peaks (graph, false, true);
    }
  fit_canvas (canvas);
  wait (ready);
  send (_move (canvas, .36, .5) + "click 3");
  _peaks (graph, true, true);
  send (_move (canvas, .22, .4) + "mousedown 1 " + _move (canvas, .3, .6));
  _peaks (graph, true, false);
  send ("mouseup 1");
  wait (ready);
  _press (add);
  auto *lock = picker_widget (panel, "lock sample");
  _press (lock);
  check (gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (lock)));
  _press (arm);
  _peaks (graph, true, true);
  check (!gtk_widget_get_sensitive (add));
  _press (arm);
  send (_move (canvas, .71, .47) + "click 1");
  _peaks (graph, false, true);
  _press (add);
  _press (GTK_WIDGET (marks));
  const auto width = gtk_widget_get_width (small);
  gtk_drop_down_set_selected (model, 8);
  gtk_drop_down_set_selected (stat, 2);
  check (reading () == "◎");
  wait ([&] { return gtk_widget_get_width (small) > width; });
  d.settings ().save ();
  {
    settings_store restored (d.settings ().file ());
    for (const auto *name :
         { "colorpicker_large", "colorpicker_display_samples",
           "colorpicker_restrict_histogram" })
      check (restored.get (setting<bool>{ "ui_last", name, "" }));
  }
  _press (reset);
  _peaks (graph, true, true);
  check (!gtk_widget_is_sensitive (add) && !gtk_check_button_get_active (marks)
         && gtk_check_button_get_active (restrict_scope)
         && gtk_widget_get_visible (large));
  check (!find (panel,
                [] (GtkWidget *w)
                  {
                    return GTK_IS_TOGGLE_BUTTON (w)
                           && !g_strcmp0 ("lock sample",
                                          gtk_widget_get_tooltip_text (w));
                  }));
  check (reading () == "0   0   0" && gtk_drop_down_get_selected (stat) == 0);
  _press (arm, 3);
  _peaks (graph, true, false);
  _press (arm);
  _peaks (graph, true, true);
  set_magnification (canvas, { zoom_mode::fixed, 1. });
  wait ([&] { return ready () && canvas_mapping (canvas)->grid.scale == 1; });
  const auto point = [&] (int x, int y, std::string_view expected)
    {
      const auto map = canvas_mapping (canvas).value ();
      const auto p = map.forward ({ x - .5, y - .5 });
      check (p.x >= 0 && p.x < gtk_widget_get_width (canvas) && p.y >= 0
             && p.y < gtk_widget_get_height (canvas));
      send (_move (canvas, p.x / gtk_widget_get_width (canvas),
                   p.y / gtk_widget_get_height (canvas))
            + "click 1");
      gtk_test_widget_wait_for_draw (canvas);
      wait (ready);
      g_print ("position %d,%d gives %s\n", x, y, gtk_label_get_text (value));
      check (reading () == expected);
    };
  const auto edges = [&]
    {
      point (319, 240, "56   80   104");
      point (320, 240, "208   184   160");
      point (-3, 240, "56   80   104");
      point (640, 240, "56   80   104");
      point (642, 240, "56   80   104");
      point (480, -3, "208   184   160");
      point (160, 480, "208   184   160");
      point (160, 482, "208   184   160");
    };
  _press (arm);
  edges ();
  _peaks (graph, false, false);
  _press (arm);
  check (editor.current () == initial && editor.revisions ().size () == count);
  check (room.add_operation ("colorzones"));
  wait (ready);
  const auto id = present (room.panels ()->prepare ("colorzones"));
  check (room.panels ()->focus (id));
  auto *tool = picker_widget (
      gtk_widget_get_parent (room.panels ()->field (id, "channel")),
      "pick GUI color");
  _press (arm, 3);
  drag (.61);
  _peaks (graph, false, true);
  g_signal_emit_by_name (tool, "clicked");
  wait ([&] { return ready () && gtk_widget_has_css_class (tool, "active"); });
  _peaks (graph, true, true);
  const auto before = editor.current ();
  edges ();
  point (480, 240, "208   184   160");
  _press (add);
  auto *saved = picker_widget (panel, "lock sample");
  auto *stored = GTK_LABEL (gtk_widget_get_prev_sibling (saved));
  point (160, 240, "56   80   104");
  check (std::string_view (gtk_label_get_text (stored)) == "208   184   160");
  _press (reset);
  wait (ready);
  check (gtk_widget_has_css_class (tool, "active")
         && reading () == "56   80   104");
  point (480, 240, "208   184   160");
  _peaks (graph, true, true);
  _press (arm, 3);
  _peaks (graph, false, true);
  check (!gtk_widget_has_css_class (tool, "active"));
  check (before == editor.current ());
}
