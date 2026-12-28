/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

#include <format>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_named (GtkWidget *root, const char *name)
{
  auto *result
      = find (root, [name] (GtkWidget *w)
                { return !g_strcmp0 (gtk_widget_get_name (w), name); });
  check (result);
  return result;
}

static std::string
_pointer (GtkWidget *root, GtkWidget *w)
{
  graphene_rect_t r;
  check (gtk_widget_compute_bounds (w, root, &r));
  const auto x = r.origin.x + .5 * r.size.width;
  const auto y = r.origin.y + .5 * r.size.height;
  auto *hit = gtk_widget_pick (root, x, y, GTK_PICK_DEFAULT);
  check (hit && (hit == w || gtk_widget_is_ancestor (hit, w)));
  const auto scale = gtk_widget_get_scale_factor (w);
  return std::format ("mousemove --window %1 {} {} ", int (x * scale),
                      int (y * scale));
}

static void
_resize (GtkWidget *window, int width, int height)
{
  const int scale = gtk_widget_get_scale_factor (window);
  send (std::format ("windowsize %1 {} {}", width * scale, height * scale));
  wait ([&] { return gtk_widget_get_width (window) == width; });
  gtk_test_widget_wait_for_draw (window);
  _pointer (window, _named (window, "log-history"));
}

static GtkWidget *
_reset (GtkWidget *root, const char *title)
{
  auto *toggle = button (root, title);
  check (toggle);
  auto *row = gtk_widget_get_parent (gtk_widget_get_parent (toggle));
  auto *menu = gtk_widget_get_last_child (row);
  auto *reset = gtk_widget_get_prev_sibling (menu);
  gtk_test_accessible_assert_role (menu, GTK_ACCESSIBLE_ROLE_BUTTON);
  gtk_test_accessible_assert_property (menu, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "panel actions");
  gtk_test_accessible_assert_role (reset, GTK_ACCESSIBLE_ROLE_BUTTON);
  gtk_test_accessible_assert_property (reset, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "reset parameters");
  return reset;
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.chrome", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  desktop d (app, paths.database, paths.home / "chrome.ini",
             [] (settings_store &s) { s.override ("layout/maximized=0"); });
  auto *root = GTK_WIDGET (d.window ());
  wait ([&] { return gtk_widget_get_mapped (root) && !d.busy (); });
  auto widths = [&]
    {
      return std::pair{ gtk_widget_get_width (_named (root, "left")),
                        gtk_widget_get_width (_named (root, "right")) };
    };
  _resize (root, 1236, 500);
  _resize (root, 1440, 960);
  const auto wide = widths ();
  check (wide == std::pair{ 295, 271 });
  check (!gtk_widget_get_sensitive (_reset (root, "selection")));
  auto *reset = _reset (root, "tagging");
  check (!d.panels ().widget ("tagging") && gtk_widget_get_sensitive (reset));
  send (_pointer (root, reset) + "click 1");
  wait ([&] { return d.panels ().widget ("tagging"); });
  check (!gtk_widget_get_mapped (d.panels ().widget ("tagging")));
  _resize (root, 1236, 500);
  const auto small = widths ();
  check (small.first >= 150 && small.second >= 150 && small != wide);
  _resize (root, 1440, 960);
  check (widths () == small);

  const auto file = paths.output / "test.tif";
  write_chart (file);
  const auto photo = import_photos (d.store (), d.events (),
                                    std::array{ prepare_import (file) })
                         .front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (photo));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  auto *page = d.editor ()->page (panel_page::modules);
  gtk_test_widget_wait_for_draw (page);
  auto *first = find (page,
                      [] (GtkWidget *w)
                        {
                          return gtk_widget_get_mapped (w)
                                 && gtk_widget_has_css_class (w, "module");
                        });
  check (first);
  auto *next = gtk_widget_get_next_sibling (first);
  while (next && !gtk_widget_get_mapped (next))
    next = gtk_widget_get_next_sibling (next);
  check (next);
  graphene_rect_t a, b;
  check (gtk_widget_compute_bounds (first, page, &a)
         && gtk_widget_compute_bounds (next, page, &b));
  check (a.origin.y + a.size.height == b.origin.y);
  auto *defaults = find (first,
                         [] (GtkWidget *w)
                           {
                             const auto *tip = gtk_widget_get_tooltip_text (w);
                             return tip
                                    && std::string_view (tip).starts_with (
                                        "reset parameters");
                           });
  check (defaults && gtk_widget_get_mapped (defaults));
  gtk_test_accessible_assert_role (defaults, GTK_ACCESSIBLE_ROLE_BUTTON);
  send (_pointer (root, defaults));
  wait (
      [&]
        {
          return gtk_widget_get_state_flags (defaults)
                 & GTK_STATE_FLAG_PRELIGHT;
        });
  check (gtk_widget_grab_focus (defaults));
  check (gtk_window_get_focus (d.window ()) == defaults);
  d.close ();
  wait ([&] { return !d.window (); });
}
