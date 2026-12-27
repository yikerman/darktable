/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "runtime/analysis.h"
#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <source_location>

using namespace dt;

static void
_wait (auto ready,
       std::source_location site = std::source_location::current ())
{
  const auto deadline = g_get_monotonic_time () + 3 * G_TIME_SPAN_SECOND;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("timed out at %u", site.line ());
}

static void
_ring (GtkWidget *grid)
{
  gtk_test_widget_wait_for_draw (grid);
  const auto w = gtk_widget_get_width (grid), h = gtk_widget_get_height (grid);
  auto *paintable = gtk_widget_paintable_new (grid);
  auto *snapshot = gtk_snapshot_new ();
  gdk_paintable_snapshot (paintable, GDK_SNAPSHOT (snapshot), w, h);
  auto *node = gtk_snapshot_free_to_node (snapshot);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, w, h);
  auto *cr = cairo_create (surface);
  gsk_render_node_draw (node, cr);
  cairo_surface_flush (surface);
  const int stride = cairo_image_surface_get_stride (surface) / 4;
  const auto *data = reinterpret_cast<std::uint32_t *> (
      cairo_image_surface_get_data (surface));
  // a*=32, b*=-32 and width .8. inspect four points on the painted ring
  const int side = std::min (w, h) - 10;
  const double cx = w * .5 + side * .125, cy = h * .5 + side * .125,
               r = side * .176;
  for (int i = 0; i < 4; ++i)
    {
      const int x = int (cx + std::cos (i * G_PI_2) * r);
      const int y = int (cy + std::sin (i * G_PI_2) * r);
      const auto pixel = data[stride * y + x];
      for (int shift : { 0, 8, 16 })
        if (std::abs (int ((pixel >> shift) & 255) - 179) > 3)
          g_error ("missing ring at %d,%d (%08x) on %d x %d", x, y, pixel, w,
                   h);
    }
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  gsk_render_node_unref (node);
  g_object_unref (paintable);
}

static void
_send (GtkWidget *area, const char *sequence)
{
  graphene_point_t from{ gtk_widget_get_width (area) * .5f,
                         gtk_widget_get_height (area) * .5f },
      to;
  if (!gtk_widget_compute_point (area, GTK_WIDGET (gtk_widget_get_root (area)),
                                 &from, &to))
    g_error ("missing grid bounds");
  const int scale = gtk_widget_get_scale_factor (area);
  const auto command
      = "xdotool search --onlyvisible --name ^dt-grid$ mousemove --window %1 "
        + std::to_string (int (to.x * scale)) + " "
        + std::to_string (int (to.y * scale)) + " " + sequence;
  int status;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("failed to replay %s", command.c_str ());
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "original";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &actions = image->actions;
  auto &editor = image->document.editor;
  const instance_id id{ 1 };
  if (actions.send (editor.id (),
                    add_instance{ { id, defaults ("monochrome") } })
      != action_result::changed)
    return 1;
  const auto read = [&] { return editor.current ()->stack.front ().params; };
  sample_receiver pending;
  {
    auto def
        = std::ranges::find (editor_panels (), std::string_view ("monochrome"),
                             &panel_definition::name);
    auto quick = def->quick ({ editor, actions, events, {} }, id);
    g_object_ref_sink (quick.widget);
    auto *pick = gtk_widget_get_last_child (quick.primary);
    if (!GTK_IS_BUTTON (pick) || gtk_widget_get_sensitive (pick))
      return 16;
    quick.unbind ();
    g_object_unref (quick.widget);
  }
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_title (window, "dt-grid");
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  int small;
  {
    panel_stack panels (
        host, store, image, events, {}, 0, editor_panels (), {}, {},
        [&] (instance_id instance, measurement_space space,
             sample_receiver receive)
          {
            if (id == instance && space == measurement_space::lab)
              pending = std::move (receive);
          });
    gtk_window_present (window);
    if (!panels.focus (id))
      return 2;
    auto *area = panels.control (id);
    auto *highlight = gtk_widget_get_next_sibling (area);
    auto *picker = gtk_widget_get_last_child (highlight);
    if (!GTK_IS_BUTTON (picker) || gtk_widget_get_next_sibling (highlight))
      return 15;
    gtk_test_widget_wait_for_draw (area);
    gtk_test_accessible_assert_property (GTK_ACCESSIBLE (area),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "virtual color filter");
    gtk_widget_activate_action (GTK_WIDGET (panels.menu (id)),
                                "prompt.activate", "u", 1u);
    if (read ()
        != preset ("monochrome", operation ("monochrome").presets.at (0)))
      return 3;
    gtk_spin_button_set_value (bauhaus::entry (highlight), .6);
    gtk_test_widget_wait_for_draw (area);
    const auto base = editor.current ();
    _send (area, "mousedown 1 mousemove_relative 30 -20 mouseup 1");
    _wait ([&] { return !editor.dragging () && editor.current () != base; });
    if (read ().get ("a") <= 0 || read ().get ("b") <= 0
        || read ().get ("size") != 2.3f)
      return 4;
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || editor.current () != base)
      return 5;
    _send (area, "click 4");
    _wait ([&] { return std::abs (read ().get ("size") - 2.4f) < .001f; });
    _send (area, "mousemove_relative 14 20 click --repeat 2 --delay 50 1");
    _wait ([&] { return read ().get ("size") == 2 && !editor.dragging (); });
    if (read ().get ("a") != 0 || read ().get ("b") != 0
        || read ().get ("highlights") != .6f)
      g_error ("reset a=%f b=%f h=%f", read ().get ("a"), read ().get ("b"),
               read ().get ("highlights"));
    _send (area, "key Right");
    _wait ([&] { return read ().get ("a") == 1; });
    g_signal_emit_by_name (picker, "clicked");
    if (!pending)
      return 7;
    auto stale = pending;
    g_signal_emit_by_name (picker, "clicked");
    const picker_values sample{ { 53, 32, -32 },
                                { 50, 0, -51.2f },
                                { 56, 64, -12.8f } };
    stale (sample);
    if (read ().get ("a") != 1)
      return 8;
    pending (sample);
    if (read ().get ("a") != 32 || read ().get ("b") != -32
        || read ().get ("size") != .8f)
      return 9;
    _ring (area);
    small
        = std::min (gtk_widget_get_width (area), gtk_widget_get_height (area));
    const auto edited = editor.current ();
    if (!panels.reset (id) || read () != defaults ("monochrome"))
      return 10;
    actions.send (editor.id (), undo{});
    if (editor.current () != edited)
      return 11;
    g_signal_emit_by_name (picker, "clicked");
  }
  const auto saved = editor.current ();
  pending ({ { 53, 0, 0 }, {}, {} });
  if (editor.current () != saved || !image->document.save (store, events))
    return 12;
  auto next = std::make_shared<bound_image> (store, version, events);
  if (*next->document.editor.current () != *saved)
    return 13;
  {
    panel_stack panels (host, store, next, events, {}, 0, editor_panels (),
                        {});
    if (!panels.focus (id))
      return 14;
    auto *area = panels.control (id);
    gtk_widget_set_size_request (area, small + 90, small + 90);
    _wait (
        [&]
          {
            return std::min (gtk_widget_get_width (area),
                             gtk_widget_get_height (area))
                   > small + 50;
          });
    _ring (area);
  }
  gtk_window_destroy (window);
}
