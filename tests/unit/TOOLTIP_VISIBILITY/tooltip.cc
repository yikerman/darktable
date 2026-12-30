/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/bauhaus/controls.h"

#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
void
_enable (desk &d, bool enabled)
{
  d.change_settings (
      [=] (settings_store &s)
        { s.set_text ("ui", "tooltips", enabled ? "1" : "0"); });
}

GtkWidget *
_dialog (GtkWindow *parent)
{
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_transient_for (window, parent);
  gtk_window_set_title (window, "dt-tooltip");
  gtk_window_set_decorated (window, false);
  gtk_window_set_default_size (window, 440, 280);
  auto *rows = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
  gtk_window_set_child (window, rows);
  gtk_window_present (window);
  return rows;
}

void
_hover (GtkWidget *widget)
{
  auto *root = GTK_WIDGET (gtk_widget_get_root (widget));
  wait ([&] { return gtk_widget_get_mapped (widget); });
  gtk_test_widget_wait_for_draw (widget);
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (widget, root, &bounds));
  const auto scale = gtk_widget_get_scale_factor (widget);
  const int x = (bounds.origin.x + bounds.size.width / 2) * scale;
  const int y = (bounds.origin.y + bounds.size.height / 2) * scale;
  send (std::format ("search --onlyvisible --name '^{}$' windowfocus "
                     "--sync mousemove --window %1 {} {}",
                     gtk_window_get_title (GTK_WINDOW (root)), x, y));
}

GtkWidget *
_popup (GtkWidget *rows)
{
  return find (GTK_WIDGET (gtk_widget_get_root (rows)),
               [] (GtkWidget *w)
                 {
                   return gtk_widget_get_mapped (w) && GTK_IS_NATIVE (w)
                          && GDK_IS_POPUP (
                              gtk_native_get_surface (GTK_NATIVE (w)));
                 });
}

void
_hidden (GtkWidget *rows,
         std::source_location site = std::source_location::current ())
{
  // an empty or transparent surface is a failure too
  wait ([&] { return !_popup (rows); }, 1, site);
  const auto end = g_get_monotonic_time () + 800 * G_TIME_SPAN_MILLISECOND;
  wait (
      [&]
        {
          check (!_popup (rows), site);
          return g_get_monotonic_time () >= end;
        },
      2, site);
}

void
_shown (GtkWidget *rows, const char *text,
        std::source_location site = std::source_location::current ())
{
  wait (
      [&]
        {
          if (auto *popup = _popup (rows))
            return find (popup,
                         [=] (GtkWidget *w)
                           {
                             return GTK_IS_LABEL (w)
                                    && gtk_widget_get_mapped (w)
                                    && !g_strcmp0 (
                                        gtk_label_get_label (GTK_LABEL (w)),
                                        text);
                           })
                   != nullptr;
          return false;
        },
      2, site);
}

void
_exercise (desk &d)
{
  auto *rows = _dialog (d.window ());
  auto *ordinary = gtk_label_new ("ordinary");
  gtk_widget_set_tooltip_text (ordinary, "original");
  gtk_accessible_update_property (GTK_ACCESSIBLE (ordinary),
                                  GTK_ACCESSIBLE_PROPERTY_DESCRIPTION,
                                  "accessible help", -1);
  gtk_box_append (GTK_BOX (rows), ordinary);
  auto *local = gtk_label_new ("ineligible");
  gtk_widget_set_tooltip_text (local, "local");
  gtk_widget_set_has_tooltip (local, false);
  gtk_box_append (GTK_BOX (rows), local);
  auto *slider = bauhaus::slider ("threshold", { .max = 100, .suffix = "%" },
                                  20, [] (drag_phase, double)
                                    { g_error ("hover changed the value"); });
  gtk_box_append (GTK_BOX (rows), slider);
  auto *track = bauhaus::track (slider);

  _hover (ordinary);
  _shown (rows, "original");
  _enable (d, false);
  _hidden (rows);
  check (gtk_widget_get_has_tooltip (ordinary)
         && !g_strcmp0 (gtk_widget_get_tooltip_text (ordinary), "original"));
  gtk_test_accessible_assert_property (
      ordinary, GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, "accessible help");
  gtk_widget_set_tooltip_markup (ordinary, "new <b>help</b>");
  _hidden (rows);
  _enable (d, true);
  _shown (rows, "new <b>help</b>");

  _enable (d, false);
  _hover (track);
  _hidden (rows);
  check (gtk_widget_get_has_tooltip (slider)
         && !gtk_widget_get_tooltip_text (slider));
  gtk_test_accessible_assert_property (track, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "threshold");
  _enable (d, true);
  _shown (rows, "<b>50%</b>");
  _enable (d, false);
  _hidden (rows);
  gtk_widget_set_tooltip_text (slider, "threshold");
  _enable (d, true);
  _shown (rows, "threshold\n<b>50%</b>");
  check (bauhaus::value (slider) == 20);
  _hover (local);
  _hidden (rows);
  check (!gtk_widget_get_has_tooltip (local)
         && !g_strcmp0 (gtk_widget_get_tooltip_text (local), "local"));

  _enable (d, false);
  auto held = gtk::hold (ordinary);
  gtk_box_remove (GTK_BOX (rows), ordinary);
  gtk_window_destroy (GTK_WINDOW (gtk_widget_get_root (rows)));
  rows = _dialog (d.window ());
  gtk_box_append (GTK_BOX (rows), ordinary);
  auto *late = gtk_label_new ("assigned after mapping");
  gtk_box_append (GTK_BOX (rows), late);
  _hover (ordinary);
  _hidden (rows);
  gtk_widget_set_has_tooltip (ordinary, false);
  gtk_widget_set_tooltip_text (late, "new & late");
  _hover (late);
  _hidden (rows);
  _enable (d, true);
  _shown (rows, "new &amp; late");
  check (!gtk_widget_get_has_tooltip (ordinary)
         && !g_strcmp0 (gtk_widget_get_tooltip_markup (ordinary),
                        "new <b>help</b>"));
  _enable (d, false);
  gtk_window_destroy (GTK_WINDOW (gtk_widget_get_root (rows)));
}
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.tooltips", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  {
    cases::desktop d (app, paths.database);
    _exercise (d);
  }
  {
    cases::desktop d (app, paths.home / "next.db");
    check (d.settings ().text ("ui", "tooltips") == "0");
    save_style (d.store (), "warm",
                checked (validate_fragment (
                    { { { { 1 }, exposure_settings{ 1 } } }, {} })));
    check (d.panels ().reveal ("styles"));
    auto *panel = d.panels ().widget ("styles");
    auto *row = find (panel, [] (GtkWidget *widget)
                        { return GTK_IS_LIST_BOX_ROW (widget); });
    check (row && gtk_widget_get_has_tooltip (row));
    check (gtk_widget_grab_focus (row));
    _hover (row);
    _hidden (panel);
    const auto binding = [&] (GdkModifierType mods, std::string_view name)
      {
        const auto action
            = d.actions ().match ({ GDK_KEY_t, mods }, d.view ());
        check (action && action->name == name);
      };
    binding ({}, "view/tethering");
    binding (GDK_CONTROL_MASK, "tagging/tag");
    binding (GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK),
             "panels/top");
    binding (GDK_SHIFT_MASK, "tooltips");

    send ("key shift+t");
    wait ([&] { return shortcut_feedback (d, "tooltips on"); });
    _shown (panel, "warm");
    send ("key shift+t");
    wait ([&] { return shortcut_feedback (d, "tooltips off"); });
    _hidden (panel);
    send ("key shift+t");
    wait ([&] { return shortcut_feedback (d, "tooltips on"); });
    _shown (panel, "warm");

    auto *search
        = find (panel, [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); });
    check (search && gtk_widget_grab_focus (search));
    send ("key shift+t");
    wait (
        [&]
          {
            return !g_strcmp0 (gtk_editable_get_text (GTK_EDITABLE (search)),
                               "T");
          });
    check (d.settings ().text ("ui", "tooltips") == "1");
  }
  {
    cases::desktop d (app, paths.database);
    check (d.settings ().text ("ui", "tooltips") == "1");
    check (d.run ("preferences"));
    wait ([] { return window ("preferences"); });
    auto *dialog = GTK_WIDGET (window ("preferences"));
    auto *toggle = find (dialog,
                         [] (GtkWidget *w)
                           {
                             return GTK_IS_CHECK_BUTTON (w)
                                    && !g_strcmp0 (gtk_check_button_get_label (
                                                       GTK_CHECK_BUTTON (w)),
                                                   "tooltips");
                           });
    check (toggle && gtk_check_button_get_active (GTK_CHECK_BUTTON (toggle)));
    gtk_check_button_set_active (GTK_CHECK_BUTTON (toggle), false);
    click (dialog, "apply");
    check (!window ("preferences")
           && d.settings ().text ("ui", "tooltips") == "0");
  }
}
