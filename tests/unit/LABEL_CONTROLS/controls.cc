/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/keywords.h"
#include "session/jobs/export_batch.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/metadata_tags.hpp"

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
  auto open = [&]
    {
      run_for (.2);
      gtk_widget_grab_focus (GTK_WIDGET (suggest));
      check (d.actions ().match ({ GDK_KEY_t, GDK_CONTROL_MASK }, d.view ())
             == d.actions ().find ("tagging/tag"));
      send ("windowfocus --sync key ctrl+t");
      wait (popup);
    };
  open ();
  send ("type --delay 30 wa");
  wait (
      [&]
        {
          return popup ()
                 && std::string_view (
                        gtk_editable_get_text (GTK_EDITABLE (popup ())))
                        == "water";
        });
  int start, end;
  check (
      gtk_editable_get_selection_bounds (GTK_EDITABLE (popup ()), &start, &end)
      && start == 2 && end == 5);
  send ("key Return");
  wait ([&] { return !popup (); });
  check (facts (second) == std::set<std::string>{ "water" }
         && d.run ("catalog/undo"));
  auto complete = [&]
    {
      open ();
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

static GtkCheckButton *
_option (GtkWidget *row, const char *caption)
{
  check (row);
  auto *w
      = find (row,
              [caption] (GtkWidget *w)
                {
                  return GTK_IS_CHECK_BUTTON (w)
                         && !g_strcmp0 (caption, gtk_check_button_get_label (
                                                     GTK_CHECK_BUTTON (w)));
                });
  check (w);
  return GTK_CHECK_BUTTON (w);
}

static GtkGrid *
_information_grid (GtkWidget *panel)
{
  auto *grid = find (panel, [] (GtkWidget *w) { return GTK_IS_GRID (w); });
  check (grid);
  return GTK_GRID (grid);
}

static std::string
_detail (GtkWidget *panel, const char *label)
{
  auto *grid = _information_grid (panel);
  for (int row = 0;; ++row)
    {
      auto *key = gtk_grid_get_child_at (grid, 0, row);
      if (!key)
        return {};
      if (std::string_view (gtk_label_get_text (GTK_LABEL (key))) == label)
        return gtk_label_get_text (
            GTK_LABEL (gtk_grid_get_child_at (grid, 1, row)));
    }
}

static void
_metadata (desk &d, version_id first, version_id second)
{
  auto *info = _reveal (d, "metadata_view");
  auto select = [&] (version_id id)
    {
      check (d.browse ().select ({ d.browse ().generation (), id }));
      d.panels ().update ();
    };
  select (first);
  check (_detail (info, "filename") == "a.tif"
         && _detail (info, "model") == "A"
         && _detail (info, "correction (model)") == "X"
         && _detail (info, "flags") == "0....h......."
         && _detail (info, "exposure") == "1/2"
         && _detail (info, "35mm equiv focal length") == "45.0 mm"
         && _detail (info, "latitude") == "N 08° 30.000'"
         && _detail (info, "export width") == "-");
  const auto date = _detail (info, "datetime");
  d.settings ().set (labels::show_milliseconds, true);
  d.panels ().update ();
  check (_detail (info, "datetime") == date + ".123");
  d.settings ().set (labels::show_milliseconds, false);
  d.panels ().update ();
  check (_detail (info, "datetime") == date);
  check (d.run ("select/all"));
  d.panels ().update ();
  check (_detail (info, "image id") == "<various values>"
         && _detail (info, "filename") == "<various values>"
         && _detail (info, "model") == "A"
         && _detail (info, "correction (model)") == "<various values>"
         && _detail (info, "latitude") == "N 08° 30.000'"
         && _detail (info, "longitude") == "<various values>"
         && _detail (info, "tags") == "<various values>");
  check (d.run ("select/none"));
  d.panels ().update ();
  check (_detail (info, "model") == "-" && _detail (info, "filename") == "-"
         && _detail (info, "tags") == "-");
  select (second);
  auto *dialog = _preferences (info, "metadata settings");
  gtk_check_button_set_active (_option (_named (dialog, "group"), "visible"),
                               false);
  click (dialog, "cancel");
  check (!_detail (info, "group id").empty ());
  dialog = _preferences (info, "metadata settings");
  gtk_check_button_set_active (_option (_named (dialog, "group"), "visible"),
                               false);
  _drag (_label (dialog, "filmroll"), _label (dialog, "filename"));
  click (dialog, "save");
  wait ([&] { return _detail (info, "group id").empty (); });
  check (std::string_view (gtk_label_get_text (GTK_LABEL (
             gtk_grid_get_child_at (_information_grid (info), 0, 0))))
         == "image id");
  auto *editor = _reveal (d, "metadata");
  save_setting (d.store (), "metadata_fields", "credit", "credit");
  d.panels ().update ();
  dialog = _preferences (editor, "metadata settings");
  gtk_check_button_set_active (_option (_named (dialog, "title"), "visible"),
                               false);
  gtk_check_button_set_active (_option (_named (dialog, "credit"), "private"),
                               true);
  auto *description = _named (dialog, "description");
  auto *entry
      = find (description, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), "caption");
  _drag (_label (dialog, "creator"), _label (dialog, "title"));
  click (dialog, "save");
  wait ([&] { return _label (editor, "caption"); });
  check (!gtk_widget_get_mapped (_named (editor, "title")));
  const auto fields = labels::editor_fields (d);
  check (std::ranges::find (fields, "creator", &labels::metadata_field::key)
         < std::ranges::find (fields, "description",
                              &labels::metadata_field::key));
  const settings_store saved (d.settings ().file ());
  export_settings output;
  output.metadata = { "credit", "title", "description" };
  output.output.metadata = { { "credit", "stale" }, { "title", "stale" } };
  labels::filter_metadata (saved, output);
  auto packet
      = file_destination (output, read_item (d.store (), first), "a.tif");
  check (packet.metadata == metadata_fields{ { "description", "visible" } });
  const auto reopened
      = labels::ordered_fields (saved, false, labels::information_fields (d));
  check (
      reopened.front ().key == "id"
      && !std::ranges::find (reopened, "group", &labels::metadata_field::key)
              ->visible);
  check (d.open (first));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  auto *dark = _reveal (d, "metadata_view");
  d.panels ().update ();
  check (_detail (dark, "export width") == _detail (dark, "width")
         && _detail (dark, "export width") != "-"
         && !d.editor ()->processed_bounds (second));
  check (d.show ("lighttable"));
  wait ([&] { return !d.busy () && d.view () == "lighttable"; });
  auto *restored = _reveal (d, "metadata_view");
  check (_detail (restored, "group id").empty ()
         && _label (restored, "caption"));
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
  auto one = prepare_import (a), two = prepare_import (b);
  one.initial.rating = 0;
  one.metadata["model"] = two.metadata["model"] = "A";
  one.metadata["focal_length"] = "30";
  one.metadata["crop_factor"] = "1.5";
  one.metadata["gps"] = "8.5,-17";
  two.metadata["gps"] = "8.5,12";
  one.metadata["exposure"] = "0.5";
  one.metadata["capture_time"] = "2026-12-26T12:34:56.123";
  one.initial.metadata = { { "model", "X" },
                           { "title", "hidden" },
                           { "credit", "private" },
                           { "description", "visible" } };
  const auto ids
      = import_photos (d.store (), d.events (), std::array{ one, two });
  wait ([&] { return d.browse ().size () == 2 && !d.busy (); });
  _tags (d, ids.front (), ids.back ());
  _metadata (d, ids.front (), ids.back ());
  wait ([&] { return !d.busy (); });
}
