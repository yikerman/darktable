/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/chart/editor.h"
#include "tests/unit/support/profile.h"

#include <fstream>
#include <string_view>

namespace
{
GtkWidget *
_find (GtkWidget *node, const auto &matches)
{
  if (matches (node))
    return node;
  for (auto *child = gtk_widget_get_first_child (node); child;
       child = gtk_widget_get_next_sibling (child))
    if (auto *result = _find (child, matches))
      return result;
  return nullptr;
}

void
_click (GtkWidget *root, const char *label)
{
  auto *button = _find (
      root,
      [&] (GtkWidget *w)
        {
          return GTK_IS_BUTTON (w)
                 && !g_strcmp0 (gtk_button_get_label (GTK_BUTTON (w)), label);
        });
  if (!button)
    g_error ("chart action not found: %s", label);
  g_signal_emit_by_name (button, "clicked");
}

void
_wait (auto ready)
{
  const auto deadline = g_get_monotonic_time () + G_TIME_SPAN_SECOND * 4;
  while (!ready () && g_get_monotonic_time () < deadline)
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (1000);
    }
  if (!ready ())
    g_error ("chart update timed out");
}
}

int
main ()
{
  dt::cases::profile paths;
  const auto source = paths.home / "source.ppm";
  const auto layout = paths.home / "chart.cht";
  {
    std::ofstream file (source);
    file << "P3\n20 20\n255\n";
    for (int i = 0; i < 400; ++i)
      file << (i / 20) * 10 << " 150 " << (i % 20) * 10 << '\n';
  }
  std::ofstream (layout)
      << "BOXES 4\nY 1 2 A B 10 10 0 0 10 10\n\nBOX_SHRINK 1\n";
  auto *app = gtk_application_new ("org.darktable.test.chart",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  auto *window = dt::chart::open_editor (app, { source, layout, source });
  auto *root = gtk_window_get_child (window);
  auto ready = [&] { return gtk_widget_get_sensitive (root); };
  _wait (ready);
  gtk_test_widget_wait_for_draw (root);
  auto *view
      = _find (root, [] (GtkWidget *w) { return GTK_IS_COLUMN_VIEW (w); });
  if (!view)
    return 2;
  auto *rows
      = G_LIST_MODEL (gtk_column_view_get_model (GTK_COLUMN_VIEW (view)));
  if (g_list_model_get_n_items (rows) != 4)
    return 3;
  _click (root, "fit calibration");
  _wait (ready);
  if (!_find (root,
              [] (GtkWidget *w)
                {
                  return GTK_IS_LABEL (w)
                         && std::string_view (
                                gtk_label_get_text (GTK_LABEL (w)))
                                .starts_with ("calibrated");
                }))
    return 4;

  auto *area = _find (root,
                      [] (GtkWidget *w)
                        {
                          return GTK_IS_DRAWING_AREA (w)
                                 && GTK_IS_OVERLAY (gtk_widget_get_parent (w));
                        });
  if (!area)
    return 5;
  auto *all = gtk_widget_observe_controllers (area);
  GtkGestureDrag *drag = nullptr;
  for (guint i = 0; i < g_list_model_get_n_items (all); ++i)
    {
      auto *controller = g_list_model_get_item (all, i);
      if (GTK_IS_GESTURE_DRAG (controller))
        drag = GTK_GESTURE_DRAG (controller);
      else
        g_object_unref (controller);
    }
  g_object_unref (all);
  if (!drag)
    return 6;
  const auto left = std::max (
      0., (gtk_widget_get_width (area) - gtk_widget_get_height (area)) * .5);
  const auto top = std::max (
      0., (gtk_widget_get_height (area) - gtk_widget_get_width (area)) * .5);
  g_signal_emit_by_name (drag, "drag-begin", left, top);
  g_signal_emit_by_name (drag, "drag-update", 20., 25.);
  g_signal_emit_by_name (drag, "drag-end", 20., 25.);
  g_object_unref (drag);
  _wait (ready);
  if (g_list_model_get_n_items (rows) != 4
      || !_find (root,
                 [] (GtkWidget *w)
                   {
                     return GTK_IS_LABEL (w)
                            && std::string_view (
                                   gtk_label_get_text (GTK_LABEL (w)))
                                   .starts_with ("measured");
                   }))
    return 7;
  _click (root, "reset corners");
  _wait (ready);
  _click (root, "save measurements");
  gtk_window_destroy (window);
  auto *pending = dt::chart::open_editor (app, { source, layout, source });
  gtk_window_destroy (pending);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  g_object_unref (app);
}
