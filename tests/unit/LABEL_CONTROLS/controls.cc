/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/keywords.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

#include <format>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_named (GtkWidget *root, const char *name)
{
  return find (root, [name] (GtkWidget *w)
                 { return !g_strcmp0 (gtk_widget_get_name (w), name); });
}

static GtkWidget *
_label (GtkWidget *root, const char *text)
{
  return find (root,
               [text] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w)
                          && !g_strcmp0 (text,
                                         gtk_label_get_text (GTK_LABEL (w)));
                 });
}

static GtkWidget *
_reveal (desk &d, const char *name)
{
  check (d.panels ().reveal (name));
  auto *panel = d.panels ().widget (name);
  wait (
      [&]
        {
          return gtk_widget_get_mapped (panel)
                 && gtk_revealer_get_child_revealed (
                     GTK_REVEALER (gtk_widget_get_parent (panel)));
        });
  gtk_test_widget_wait_for_draw (panel);
  return panel;
}

static GtkWidget *
_preferences (GtkWidget *panel, const char *title)
{
  auto *header = gtk_widget_get_prev_sibling (gtk_widget_get_parent (panel));
  auto *menu = gtk_widget_get_last_child (header);
  g_signal_emit_by_name (menu, "clicked");
  auto *popup
      = find (menu, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (popup && activate_preset (GTK_POPOVER (popup), "preferences..."));
  wait ([&] { return window (title); });
  auto *dialog = GTK_WIDGET (window (title));
  gtk_test_widget_wait_for_draw (dialog);
  return dialog;
}

static void
_drag (GtkWidget *from, GtkWidget *to, bool cancel = false)
{
  check (from && to);
  gtk_test_widget_wait_for_draw (from);
  const auto move = [] (GtkWidget *widget, int dx = 0)
    {
      auto *root = GTK_WIDGET (gtk_widget_get_root (widget));
      graphene_rect_t r;
      check (gtk_widget_compute_bounds (widget, root, &r));
      const auto scale = gtk_widget_get_scale_factor (widget);
      return std::format (
          "search --onlyvisible --name '^{}$' mousemove --window %1 {} {} ",
          gtk_window_get_title (GTK_WINDOW (root)),
          int ((r.origin.x + r.size.width / 2 + dx) * scale),
          int ((r.origin.y + r.size.height / 2) * scale));
    };
  const auto start = move (from);
  const auto shift = move (from, 24);
  const auto end = move (to);
  const auto approach = move (to, -24);
  const auto near = move (to, -12);
  const auto closer = move (to, -6);
  send ("windowfocus --sync " + start + "mousedown 1");
  run_for (.05);
  send (shift);
  run_for (.1);
  send (approach);
  run_for (.08);
  send (near);
  run_for (.08);
  send (closer);
  run_for (.08);
  send (end);
  run_for (.1);
  if (cancel)
    {
      send ("key Escape");
      run_for (.2);
    }
  send ("mouseup 1");
  run_for (.15);
}

static void
_tags (desk &d, version_id first, version_id second)
{
  auto &store = d.store ();
  auto &browse = d.browse ();
  auto *root = GTK_WIDGET (d.window ());
  auto *panel = _reveal (d, "tagging");
  auto *dictionary = _named (panel, "dictionary");
  auto *attached = _named (panel, "attached");
  auto toggle = [panel] (const char *tip)
    {
      auto *w = find (panel,
                      [tip] (GtkWidget *w)
                        {
                          return GTK_IS_TOGGLE_BUTTON (w)
                                 && !g_strcmp0 (
                                     tip, gtk_widget_get_tooltip_text (w));
                        });
      check (w);
      return GTK_TOGGLE_BUTTON (w);
    };
  auto *internal = toggle ("toggle show or not darktable tags");
  auto *tree = toggle ("tree view");
  auto *suggest = toggle ("toggle list with / without suggestion");
  check (!gtk_toggle_button_get_active (internal)
         && !gtk_toggle_button_get_active (tree)
         && !gtk_toggle_button_get_active (suggest));
  check (browse.select ({ browse.generation (), first }));
  auto *entry = find (panel, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  gtk_editable_set_text (GTK_EDITABLE (entry), "places,places|bay,water");
  g_signal_emit_by_name (entry, "activate");
  auto facts = [&] (version_id id) { return read_facts (store, id).tags; };
  const auto initial = facts (first);
  check (initial == std::set<std::string>{ "places", "places|bay", "water" });
  wait ([&] { return _label (dictionary, "✓ places|bay (1)"); });
  check (!_label (attached, "darktable|format|tif"));
  gtk_toggle_button_set_active (internal, true);
  wait ([&] { return _label (attached, "darktable|format|tif"); });
  check (!_label (dictionary, "darktable|format|tif")
         && list_tags (store).size () == 3);
  gtk_toggle_button_set_active (suggest, true);
  check (!g_list_model_get_n_items (
      G_LIST_MODEL (gtk_list_view_get_model (GTK_LIST_VIEW (dictionary)))));
  check (browse.select ({ browse.generation (), second }));
  wait ([&] { return _label (dictionary, "places|bay (1)"); });
  auto *prefs = _preferences (panel, "tagging settings");
  click (prefs, "cancel");
  auto popup = [&] { return _named (root, "tag-completion"); };
  auto complete = [&]
    {
      run_for (.2);
      gtk_widget_grab_focus (GTK_WIDGET (suggest));
      check (d.actions ().match ({ GDK_KEY_t, GDK_CONTROL_MASK }, d.view ())
             == d.actions ().find ("tagging/tag"));
      send ("windowfocus --sync key ctrl+t");
      wait (popup);
      gtk_editable_set_text (GTK_EDITABLE (popup ()), "rivière, ");
      gtk_editable_set_position (GTK_EDITABLE (popup ()), -1);
      send ("type --delay 30 ba");
      run_for (.2);
      check (popup ());
      send ("key Down Return");
      wait (
          [&]
            {
              return popup ()
                     && std::string_view (
                            gtk_editable_get_text (GTK_EDITABLE (popup ())))
                            == "rivière, places|bay";
            });
    };
  complete ();
  send ("key Escape");
  wait ([&] { return !popup (); });
  check (facts (second).empty ());
  complete ();
  check (browse.select ({ browse.generation (), first }));
  send ("key Return");
  wait ([&] { return !popup (); });
  check (facts (second) == std::set<std::string>{ "rivière", "places|bay" }
         && facts (first) == initial);
  check (d.run ("catalog/undo") && facts (second).empty ());
  send ("key alt+t");
  wait ([&] { return facts (first).contains ("rivière"); });
  check (d.run ("catalog/undo") && facts (first) == initial);
  gtk_toggle_button_set_active (tree, true);
  check (!gtk_widget_is_sensitive (GTK_WIDGET (suggest)));
  check (d.run ("tagging/tag") && !popup ()
         && posted (d, "not active with tag tree view"));
  auto places = [&] { return _label (dictionary, "✓ places (1)"); };
  auto water = [&] { return _label (dictionary, "✓ water (1)"); };
  wait ([&] { return places () && water () && !d.busy (); });
  _drag (places (), water (), true);
  check (facts (first) == initial);
  _drag (places (), water ());
  check (
      facts (first)
      == std::set<std::string>{ "water", "water|places", "water|places|bay" });
  check (d.run ("catalog/undo") && facts (first) == initial);
  gtk_toggle_button_set_active (tree, false);
  gtk_toggle_button_set_active (suggest, false);
  check (browse.select ({ browse.generation (), second }));
  auto target = [&] { return _label (dictionary, "water (1)"); };
  wait ([&]
          { return !d.busy () && d.table ()->picture (second) && target (); });
  _drag (GTK_WIDGET (d.table ()->picture (second)), target ());
  wait ([&] { return facts (second).contains ("water"); });
  check (d.run ("catalog/undo") && facts (second).empty ());
  d.panels ().expand ("tagging", false);
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.labelcontrols", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database, paths.home / "desktop.ini",
                    [] (settings_store &settings)
                      { settings.set_text ("layout", "height", "920"); });
  const auto a = paths.output / "a.tif", b = paths.output / "b.tif";
  write_chart (a, 1);
  write_chart (b, 2);
  const auto ids
      = import_photos (d.store (), d.events (),
                       std::array{ prepare_import (a), prepare_import (b) });
  wait ([&] { return d.browse ().size () == 2 && !d.busy (); });
  _tags (d, ids.front (), ids.back ());
  wait ([&] { return !d.busy (); });
}
