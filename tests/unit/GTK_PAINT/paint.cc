/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/dtgtk/paint.hpp"

#include <cstdint>
#include <cstdlib>
#include <memory>

// inspect GTK's composed result, including the native button outside the icon
static void
_check_button (GtkWidget *button, std::uint32_t foreground,
               std::uint32_t background, bool focus)
{
  const int w = gtk_widget_get_width (button),
            h = gtk_widget_get_height (button);
  GdkPaintable *paintable = gtk_widget_paintable_new (button);
  GtkSnapshot *snapshot = gtk_snapshot_new ();
  gdk_paintable_snapshot (paintable, GDK_SNAPSHOT (snapshot), w, h);
  GskRenderNode *node = gtk_snapshot_free_to_node (snapshot);
  g_assert_nonnull (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, w, h);
  auto *cr = cairo_create (surface);
  gsk_render_node_draw (node, cr);
  cairo_surface_flush (surface);
  const int stride = cairo_image_surface_get_stride (surface) / 4;
  const auto *pixels = reinterpret_cast<std::uint32_t *> (
      cairo_image_surface_get_data (surface));
  g_assert_cmphex (pixels[h / 2 * stride + w / 2], ==, foreground);
  g_assert_cmphex (pixels[h / 2 * stride + 3], ==, background);
  g_assert_cmphex (pixels[h / 2 * stride], ==,
                   focus ? 0xffff00ff : background);
  cairo_destroy (cr);
  cairo_surface_destroy (surface);
  gsk_render_node_unref (node);
  g_object_unref (paintable);
}

static void
_action (GtkWidget *, int *count)
{
  ++*count;
}

int
main ()
{
  gtk_init ();
  const char *scale = g_getenv ("GDK_SCALE");
  const int expected_scale = scale ? std::atoi (scale) : 1;
  GtkWidget *window = gtk_window_new ();
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_window_set_child (GTK_WINDOW (window), box);
  gtk_window_set_default_size (GTK_WINDOW (window), 240, 60);
  GtkCssProvider *css = gtk_css_provider_new ();
  gtk_css_provider_load_from_string (css, R"(
    button { background: white; color: black; padding: 6px; border: none; border-radius: 0;
             box-shadow: none; outline: none; transition: none; }
    .dark button { background: black; color: white; }
    button:focus-visible { outline: 2px solid magenta; outline-offset: -2px; }
    button:disabled, .dark button:disabled { color: red; opacity: 1; }
  )");
  gtk_style_context_add_provider_for_display (
      gtk_widget_get_display (window), GTK_STYLE_PROVIDER (css),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref (css);

  int history = 0, submissions = 0, draws = 0, last_width = 0;
  auto frame = std::make_shared<int> (7);
  std::weak_ptr<int> retained = frame;
  auto *canvas
      = dt::drawing_area ("proof", 100, 40,
                          [&, frame] (const dt::paint_context &ctx)
                            {
                              g_assert_cmpint (*frame, ==, 7);
                              g_assert_cmpint (ctx.scale, ==, expected_scale);
                              last_width = ctx.width;
                              ++draws;
                              cairo_paint (ctx.cr);
                            });
  frame.reset ();
  gtk_box_append (GTK_BOX (box), canvas);
  gtk_test_accessible_assert_role (canvas, GTK_ACCESSIBLE_ROLE_IMG);
  gtk_test_accessible_assert_property (canvas, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "proof");

  GtkStateFlags state{};
  auto *button = dt::icon_button (
      "reset",
      [&] (const dt::paint_context &ctx)
        {
          state = ctx.state;
          double x, y, right, bottom;
          cairo_clip_extents (ctx.cr, &x, &y, &right, &bottom);
          g_assert_cmpfloat (x, ==, 0);
          g_assert_cmpfloat (y, ==, 0);
          g_assert_cmpfloat (right, ==, ctx.width);
          g_assert_cmpfloat (bottom, ==, ctx.height);
          cairo_paint (ctx.cr);
        });
  bool checked = false;
  auto *toggle
      = dt::toggle_button ("preview",
                           [&] (const dt::paint_context &ctx)
                             {
                               checked = ctx.state & GTK_STATE_FLAG_CHECKED;
                               if (checked)
                                 cairo_paint (ctx.cr);
                             });
  gtk_box_append (GTK_BOX (box), button);
  gtk_box_append (GTK_BOX (box), toggle);
  gtk_test_accessible_assert_role (button, GTK_ACCESSIBLE_ROLE_BUTTON);
  gtk_test_accessible_assert_property (button, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "reset");
  gtk_test_accessible_assert_role (gtk_button_get_child (GTK_BUTTON (button)),
                                   GTK_ACCESSIBLE_ROLE_PRESENTATION);
  gtk_test_accessible_assert_role (toggle, GTK_ACCESSIBLE_ROLE_TOGGLE_BUTTON);
  g_signal_connect (button, "clicked", G_CALLBACK (_action), &history);
  g_signal_connect (toggle, "toggled", G_CALLBACK (_action), &submissions);

  gtk_window_present (GTK_WINDOW (window));
  gtk_test_widget_wait_for_draw (window);
  for (bool dark : { false, true })
    {
      if (dark)
        gtk_widget_add_css_class (box, "dark");
      const auto background = dark ? 0xff000000u : 0xffffffffu;
      const auto foreground = dark ? 0xffffffffu : 0xff000000u;
      gtk_widget_set_sensitive (button, true);
      gtk_widget_grab_focus (button);
      gtk_window_set_focus_visible (GTK_WINDOW (window), true);
      gtk_test_widget_wait_for_draw (window);
      g_assert_true (state & GTK_STATE_FLAG_FOCUS_VISIBLE);
      _check_button (button, foreground, background, true);

      gtk_widget_grab_focus (toggle);
      gtk_widget_set_sensitive (button, false);
      gtk_test_widget_wait_for_draw (window);
      gtk_test_accessible_assert_state (button, GTK_ACCESSIBLE_STATE_DISABLED,
                                        true);
      g_assert_true (state & GTK_STATE_FLAG_INSENSITIVE);
      _check_button (button, 0xffff0000, background, false);

      const int before = draws;
      for (int width : { 110, 120, 100 })
        {
          gtk_drawing_area_set_content_width (GTK_DRAWING_AREA (canvas),
                                              width);
          gtk_widget_queue_draw (canvas);
          gtk_test_widget_wait_for_draw (window);
          g_assert_cmpint (last_width, ==, width);
        }
      g_assert_cmpint (draws, >=, before + 3);
      g_assert_cmpint (history, ==, 0);
      g_assert_cmpint (submissions, ==, 0);
    }

  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (toggle), true);
  gtk_test_widget_wait_for_draw (window);
  gtk_test_accessible_assert_state (toggle, GTK_ACCESSIBLE_STATE_PRESSED,
                                    GTK_ACCESSIBLE_TRISTATE_TRUE);
  g_assert_true (checked);
  g_assert_cmpint (submissions, ==, 1);
  gtk_widget_queue_draw (canvas);
  gtk_window_destroy (GTK_WINDOW (window));
  g_assert_true (retained.expired ());
}
