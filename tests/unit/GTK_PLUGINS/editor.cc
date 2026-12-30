/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/chart/editor.h"
#include "tests/unit/CHART_SOURCE/inputs.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"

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
  auto pfm = [&]
    {
      return GTK_CHECK_BUTTON (
          _find (root, [] (GtkWidget *w) { return GTK_IS_CHECK_BUTTON (w); }));
    };
  auto *toggle = pfm ();
  if (!toggle)
    return 8;
  _click (root, "fit calibration");
  gtk_check_button_set_active (toggle, true);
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

  for (const auto label : { "source inset", "reference inset" })
    {
      auto *slider = _find (
          root,
          [label] (GtkWidget *w)
            {
              return GTK_IS_LABEL (w)
                     && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)), label);
            });
      while (slider && !dt::bauhaus::is_slider (slider))
        slider = gtk_widget_get_parent (slider);
      if (!slider)
        g_error ("chart slider not found: %s", label);
      const auto bounds = dt::bauhaus::visible_limits (slider);
      if (bounds.min != .5 || bounds.max != 2 || bounds.step != .01
          || bounds.reset != 1 || dt::bauhaus::value_text (slider) != "1.00")
        g_error ("%s: got range %.2f to %.2f, step %.2f, reset %.2f, value %s",
                 label, bounds.min, bounds.max, bounds.step, bounds.reset,
                 dt::bauhaus::value_text (slider).c_str ());
    }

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
  const auto photo = paths.home / "photo.pfm",
             target = paths.home / "reference.pfm";
  dt::cases::chart_layout (layout);
  dt::cases::chart_pfm (photo, { 50, 4, -3 });
  dt::cases::chart_pfm (target, { 65, -8, 7 });
  window = dt::chart::open_editor (app, { photo, layout, target });
  root = gtk_window_get_child (window);
  _wait (ready);
  toggle = pfm ();
  const auto has = [&] (std::string_view text)
    {
      return _find (root,
                    [&] (GtkWidget *w)
                      {
                        return GTK_IS_LABEL (w)
                               && gtk_label_get_text (GTK_LABEL (w)) == text;
                      });
    };
  if (!has ("photo.pfm") || !has ("chart.cht") || !has ("reference.pfm"))
    return 13;
  const auto lab = [&]
    { return has ("50.00  4.00  -3.00") && has ("65.00  -8.00  7.00"); };
  if (!toggle || gtk_check_button_get_active (toggle) || lab ())
    return 9;
  std::ofstream (photo) << "replaced";
  std::filesystem::remove (target);
  gtk_check_button_set_active (toggle, true);
  _wait (ready);
  gtk_test_widget_wait_for_draw (root);
  if (!lab ())
    return 10;
  gtk_check_button_set_active (toggle, false);
  gtk_check_button_set_active (toggle, true);
  _wait (ready);
  gtk_test_widget_wait_for_draw (root);
  if (!lab ())
    return 11;
  gtk_check_button_set_active (toggle, false);
  _wait (ready);
  gtk_test_widget_wait_for_draw (root);
  if (lab ())
    return 12;
  gtk_check_button_set_active (toggle, true);
  gtk_window_destroy (window);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  const auto invalid = paths.home / "incomplete.dat";
  std::ofstream (invalid) << "CGATS.17\n";
  window = dt::chart::open_editor (app, { source, layout, invalid });
  root = gtk_window_get_child (window);
  _wait (ready);
  if (!has ("source.ppm") || !has ("chart.cht") || has ("incomplete.dat"))
    return 14;
  gtk_window_destroy (window);
  window = dt::chart::open_editor (app, { source, invalid });
  root = gtk_window_get_child (window);
  _wait (ready);
  if (!has ("source.ppm") || has ("incomplete.dat"))
    return 15;
  gtk_window_destroy (window);
  pending = dt::chart::open_editor (app, { source, layout, invalid });
  gtk_window_destroy (pending);
  const auto table = paths.home / "colors.cgt";
  dt::cases::chart_it8 (table);
  window = dt::chart::open_editor (app, { source, layout, table });
  root = gtk_window_get_child (window);
  _wait (ready);
  gtk_test_widget_wait_for_draw (root);
  if (!has ("colors.cgt") || !has ("53.00  -8.00  12.00"))
    return 16;
  _click (root, "save measurements");
  _wait (
      []
        {
          auto *windows = gtk_window_get_toplevels ();
          for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
            {
              g_autoptr (GtkWindow) dialog
                  = GTK_WINDOW (g_list_model_get_item (windows, i));
              auto *focus = gtk_window_get_focus (dialog);
              if (GTK_IS_EDITABLE (focus)
                  && !g_strcmp0 (gtk_editable_get_text (GTK_EDITABLE (focus)),
                                 "colors.csv"))
                return true;
            }
          return false;
        });
  gtk_window_destroy (window);
  g_object_unref (app);
}
