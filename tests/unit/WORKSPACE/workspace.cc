/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"
#include <format>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_widget (desk &d, const char *name)
{
  auto *widget
      = find (GTK_WIDGET (d.window ()), [name] (GtkWidget *w)
                { return !g_strcmp0 (name, gtk_widget_get_name (w)); });
  check (widget);
  return widget;
}

static void
_cycle (desk &d, const char *action, const char *outer, const char *inner)
{
  auto *panel = _widget (d, outer), *bar = _widget (d, inner);
  for (auto [a, b] : { std::pair{ true, false },
                       { false, false },
                       { false, true },
                       { true, true } })
    {
      check (d.run (action));
      check (bool (gtk_widget_get_visible (panel)) == a
             && bool (gtk_widget_get_visible (bar)) == b);
    }
}

static std::string
_move (desk &d, GtkWidget *target, int dx = 0, int dy = 0)
{
  graphene_rect_t rect;
  check (gtk_widget_compute_bounds (target, GTK_WIDGET (d.window ()), &rect));
  const auto scale = gtk_widget_get_scale_factor (target);
  return std::format ("mousemove --window %1 {} {} ",
                      int (rect.origin.x + rect.size.width / 2 + dx) * scale,
                      int (rect.origin.y + rect.size.height / 2 + dy) * scale);
}

static void
_panels (desk &d)
{
  auto &panels = d.panels ();
  auto *root = GTK_WIDGET (d.window ());
  check (!panels.widget ("import") && !panels.widget ("export"));
  auto *from = button (root, "import");
  auto *target = button (root, "metadata and tags");
  check (from && target);
  gtk_test_widget_wait_for_draw (from);
  send (_move (d, from) + "mousedown 1 " + _move (d, target, 0, -7)
        + "mouseup 1");
  wait (
      [&]
        {
          auto *panel = panels.widget ("import");
          return panel && gtk_widget_is_ancestor (panel, _widget (d, "right"));
        });
  auto *body = GTK_REVEALER (
      gtk_widget_get_ancestor (panels.widget ("import"), GTK_TYPE_REVEALER));
  auto *scroll = GTK_SCROLLED_WINDOW (gtk_widget_get_ancestor (
      panels.widget ("import"), GTK_TYPE_SCROLLED_WINDOW));
  GtkPolicyType policy;
  gtk_scrolled_window_get_policy (scroll, nullptr, &policy);
  check (policy == GTK_POLICY_ALWAYS
         && gtk_revealer_get_transition_duration (body) == 250);
  wait ([&] { return gtk_revealer_get_child_revealed (body); });
  click (root, "metadata and tags");
  check (gtk_revealer_get_reveal_child (body));
  wait ([&] { return gtk_widget_get_mapped (panels.widget ("metadata")); });
  auto *other = GTK_REVEALER (
      gtk_widget_get_ancestor (panels.widget ("metadata"), GTK_TYPE_REVEALER));
  send (_move (d, from) + "keydown Shift click 1 keyup Shift");
  wait ([&] { return !gtk_revealer_get_reveal_child (other); });
  check (gtk_revealer_get_reveal_child (body));
  d.change_settings (
      [] (settings_store &store)
        {
          store.set_text ("lighttable/ui", "single_module", "1");
          store.set_text ("ui", "panel_scrollbars_always_visible", "0");
          store.set_text ("darkroom/ui", "transition_duration", "0");
          store.set_text ("lighttable/ui", "scroll_to_module", "1");
        });
  gtk_scrolled_window_get_policy (scroll, nullptr, &policy);
  check (policy == GTK_POLICY_AUTOMATIC
         && gtk_revealer_get_transition_duration (body) == 0);
  click (root, "metadata and tags");
  check (!gtk_revealer_get_reveal_child (body)
         && gtk_revealer_get_reveal_child (other));
  click (root, "import");
  check (gtk_revealer_get_reveal_child (body)
         && !gtk_revealer_get_reveal_child (other));
  auto *cmd = button (panels.widget ("import"), "add to library...");
  check (cmd && gtk_widget_grab_focus (cmd)
         && gtk_window_get_focus (d.window ()) == cmd);
  check (d.run ("panels/right"));
  auto *focus = gtk_window_get_focus (d.window ());
  check (!gtk_widget_get_mapped (cmd) && focus
         && gtk_widget_is_ancestor (d.table ()->widget (), focus));
  check (d.run ("panels/right"));
  auto tall = panels.add ({ .name = "tall",
                            .label = "tall",
                            .views = { "lighttable" },
                            .side = panel_side::right,
                            .position = 150,
                            .build =
                                [] (desk &)
                              {
                                auto *box = gtk_box_new (
                                    GTK_ORIENTATION_VERTICAL, 0);
                                gtk_widget_set_size_request (box, -1, 1100);
                                return panel_instance{ box };
                              },
                            .expanded = false });
  wait (
      [&]
        {
          return button (root, "tall")
                 && gtk_widget_get_width (button (root, "tall")) > 0;
        });
  click (root, "tall");
  auto *view = GTK_SCROLLED_WINDOW (gtk_widget_get_ancestor (
      panels.widget ("tall"), GTK_TYPE_SCROLLED_WINDOW));
  auto *adjustment = gtk_scrolled_window_get_vadjustment (view);
  wait ([&] { return gtk_adjustment_get_value (adjustment) > 0; });
}

static void
_filmstrip (desk &d)
{
  auto *film = d.panels ().widget ("filmstrip");
  auto *bottom = _widget (d, "bottom");
  const auto centered = [&]
    {
      auto *picture = d.table ()->picture (*d.browse ().anchor ());
      graphene_rect_t bounds;
      return picture
             && gtk_widget_compute_bounds (GTK_WIDGET (picture), film, &bounds)
             && bounds.size.width > 0
             && std::abs (bounds.origin.x + bounds.size.width / 2
                          - gtk_widget_get_width (film) / 2.)
                    <= 1;
    };
  wait ([&] { return gtk_widget_get_height (bottom) == 120 && centered (); });
  auto *handle = gtk_widget_get_last_child (bottom);
  gtk_test_widget_wait_for_draw (handle);
  send (_move (d, handle) + "mousedown 1 " + _move (d, handle, 0, -32)
        + "mouseup 1");
  wait ([&] { return gtk_widget_get_height (bottom) == 150 && centered (); });
  check (d.run ("next"));
  wait ([&] { return !d.busy () && centered (); });
  check (d.run ("panels/filmstrip") && !gtk_widget_get_mapped (film));
  check (d.run ("panels/filmstrip") && gtk_widget_get_mapped (film));
}

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.workspace",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  gtk::owned<GtkWidget> retained;
  {
    cases::desktop d (app, paths.database);
    auto a = paths.home / "a.tif", b = paths.home / "b.tif";
    write_chart (a);
    write_chart (b, 6);
    import_files (d, { a, b });
    wait ([&] { return !d.busy (); });
    _cycle (d, "panels/top", "top-hinter", "header-toolbar");
    _cycle (d, "panels/bottom", "bottom", "footer-toolbar");
    _panels (d);
    check (d.open (*d.browse ().anchor ()));
    wait ([&] { return !d.busy (); });
    _cycle (d, "panels/top", "top-hinter", "header-toolbar");
    _cycle (d, "panels/bottom", "bottom", "footer-toolbar");
    _filmstrip (d);
    retained = gtk::hold (d.panels ().widget ("filmstrip"));
    d.hide_all (true);
    check (d.show ("lighttable") && !d.alone_shown ());
    check (d.show ("darkroom") && d.alone_shown ());
  }
  {
    cases::desktop d (app, paths.database);
    check (!gtk_scrolled_window_get_child (
        GTK_SCROLLED_WINDOW (gtk_widget_get_next_sibling (
            gtk_overlay_get_child (GTK_OVERLAY (retained.get ()))))));
    g_signal_emit_by_name (
        gtk_overlay_get_child (GTK_OVERLAY (retained.get ())), "resize", 800,
        200);
    check (d.panels ().reveal ("import"));
    check (gtk_widget_is_ancestor (d.panels ().widget ("import"),
                                   _widget (d, "right")));
    check (!d.alone_shown ());
    check (d.show ("darkroom") && d.alone_shown ());
    check (d.run ("panels/right"));
    check (d.settings ().text ("layout/darkroom", "bottom_height") == "150");
    check (!d.alone_shown () && d.side_visible (panel_side::right)
           && !d.side_visible (panel_side::left));
  }
  g_object_unref (app);
}
