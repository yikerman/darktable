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
#include "ui/gui/metadata_tags.hpp"

#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;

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
_entry (GtkWidget *root)
{
  auto *widget = find (root, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (widget);
  return widget;
}

static GtkTextBuffer *
_field (GtkWidget *root, const char *name)
{
  auto *widget
      = find (root,
              [name] (GtkWidget *w)
                {
                  return GTK_IS_TEXT_VIEW (w)
                         && !g_strcmp0 (name, gtk_widget_get_name (w));
                });
  check (widget);
  return gtk_text_view_get_buffer (GTK_TEXT_VIEW (widget));
}

static void
_menu (GtkWidget *row, const char *item)
{
  auto *window = GTK_WIDGET (gtk_widget_get_root (row));
  graphene_rect_t position{};
  check (gtk_widget_compute_bounds (row, window, &position));
  check (gtk_widget_pick (window, position.origin.x + 12,
                          position.origin.y + 8, GTK_PICK_DEFAULT)
         == row);
  send (std::format ("mousemove --window %1 {} {} click 3",
                     int (position.origin.x + 12),
                     int (position.origin.y + 8)));
  const auto popup = [&]
    {
      return find (row, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
    };
  wait (popup);
  check (activate_preset (GTK_POPOVER (popup ()), item));
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.labels", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database, paths.home / "desktop.ini",
                    [] (settings_store &settings)
                      { settings.set_text ("layout", "height", "920"); });
  const auto a = paths.output / "a.tif", b = paths.output / "b.tif";
  write_chart (a, 1);
  write_chart (b, 2);
  auto first = prepare_import (a), second = prepare_import (b);
  first.metadata["model"] = "original";
  first.metadata["description"] = "evening";
  second.metadata["description"] = "morning";
  first.initial.metadata["model"] = "corrected";
  second.initial.metadata["title"] = "landscape";
  auto &store = d.store ();
  const auto ids
      = import_photos (store, d.events (), std::array{ first, second });
  auto &browse = d.browse ();
  wait ([&] { return browse.size () == 2 && !d.busy (); });
  const auto select = [&] (version_id id)
    {
      check (browse.select ({ browse.generation (), id }));
      d.panels ().update ();
    };
  const auto reveal = [&] (const char *name)
    {
      check (d.panels ().reveal (name));
      auto *widget = d.panels ().widget (name);
      wait ([&] { return gtk_widget_get_mapped (widget); });
      return widget;
    };
  select (ids.front ());
  auto *info = reveal ("metadata_view");
  check (_label (info, "original") && _label (info, "corrected")
         && _label (info, "correction (model)"));
  check (d.run ("select/all"));
  auto *editor = reveal ("metadata");
  auto *title = _field (editor, "title");
  check (!button (editor, "duplicate") && !button (editor, "apply style")
         && !button (editor, "copy edits")
         && !gtk_widget_is_sensitive (button (editor, "apply")));
  check (gtk_text_buffer_get_char_count (title) == 0
         && gtk_text_buffer_get_char_count (_field (editor, "description"))
                == 0);
  gtk_text_buffer_set_text (title, "ignored", -1);
  click (editor, "cancel");
  check (!d.history ().can_undo ());
  gtk_text_buffer_set_text (title, "harbor", -1);
  click (editor, "apply");
  auto metadata = [&] (int i) { return effective_metadata (store, ids[i]); };
  check (metadata (0).at ("title") == "harbor"
         && metadata (1).at ("title") == "harbor"
         && metadata (0).at ("description") == "evening"
         && metadata (1).at ("description") == "morning");
  check (d.run ("catalog/undo") && !metadata (0).contains ("title")
         && metadata (1).at ("title") == "landscape");
  d.panels ().update ();
  click (editor, "+");
  auto *dialog = GTK_WIDGET (window ("metadata field"));
  check (dialog);
  gtk_editable_set_text (GTK_EDITABLE (_entry (dialog)), "credit");
  click (dialog, "add");
  gtk_text_buffer_set_text (_field (editor, "credit"), "Alice", -1);
  select (ids.front ());
  check (metadata (0).at ("credit") == "Alice"
         && metadata (1).at ("credit") == "Alice");
  check (d.run ("catalog/undo") && !metadata (1).contains ("credit"));
  gtk_text_buffer_set_text (_field (editor, "description"), "", -1);
  click (editor, "apply");
  check (!metadata (0).contains ("description") && d.run ("catalog/undo")
         && metadata (0).at ("description") == "evening");
  d.panels ().expand ("metadata", false);
  auto *panel = reveal ("tagging");
  wait (
      [&]
        {
          return gtk_revealer_get_child_revealed (
              GTK_REVEALER (gtk_widget_get_parent (panel)));
        });
  auto *input = GTK_EDITABLE (_entry (panel));
  gtk_editable_set_text (input, "places,places|bay,water");
  g_signal_emit_by_name (input, "activate");
  const auto before = read_facts (store, ids.front ());
  check (before.tags.size () == 3
         && read_facts (store, ids.back ()).tags.empty ());
  check (d.run ("catalog/undo") && list_tags (store).empty ()
         && d.run ("catalog/redo"));
  d.panels ().update ();
  auto *dictionary = find (
      panel, [] (GtkWidget *w)
        { return !g_strcmp0 (gtk_widget_get_name (w), "dictionary"); });
  check (dictionary);
  auto *tree = find (panel,
                     [] (GtkWidget *w)
                       {
                         return GTK_IS_TOGGLE_BUTTON (w)
                                && !g_strcmp0 (gtk_widget_get_tooltip_text (w),
                                               "tree view");
                       });
  check (tree);
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (tree), true);
  gtk_editable_set_text (input, "bay");
  auto row = [&] { return _label (dictionary, "✓ places (1)"); };
  wait (
      [&]
        {
          return row () && _label (dictionary, "✓ bay (1)")
                 && !_label (dictionary, "✓ water (1)");
        });
  gtk_test_widget_wait_for_draw (dictionary);
  _menu (row (), "edit");
  auto *edit = GTK_WIDGET (window ("edit tag"));
  check (edit);
  for (const auto *name : { "category", "private" })
    {
      auto *choice
          = find (edit,
                  [name] (GtkWidget *w)
                    {
                      return GTK_IS_CHECK_BUTTON (w)
                             && !g_strcmp0 (name, gtk_check_button_get_label (
                                                      GTK_CHECK_BUTTON (w)));
                    });
      check (choice);
      gtk_check_button_set_active (GTK_CHECK_BUTTON (choice), true);
    }
  auto *synonyms
      = find (edit,
              [] (GtkWidget *w)
                {
                  return GTK_IS_ENTRY (w)
                         && gtk_editable_get_editable (GTK_EDITABLE (w));
                });
  check (synonyms);
  gtk_editable_set_text (GTK_EDITABLE (synonyms), "cities, locations");
  click (edit, "apply");
  check (list_tags (store).front ().tag
         == tag_definition{ "places", true, true, { "cities", "locations" } });
  d.panels ().update ();
  gtk_editable_set_text (input, "CATi");
  wait ([&] { return _label (dictionary, "✓ [places] (1)"); });
  check (d.run ("catalog/undo")
         && list_tags (store).front ().tag == tag_definition{ "places" });
  d.panels ().update ();
  gtk_editable_set_text (input, "bay");
  const auto move = [&]
    {
      wait (row);
      gtk_test_widget_wait_for_draw (dictionary);
      _menu (row (), "change path...");
      auto *dialog = GTK_WIDGET (window ("change path"));
      check (dialog);
      gtk_editable_set_text (GTK_EDITABLE (_entry (dialog)), "water");
      click (dialog, "apply");
      check (read_facts (store, ids.front ()) == before);
      GtkWidget *question = nullptr;
      auto *windows = gtk_window_get_toplevels ();
      for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
        {
          g_autoptr (GtkWindow) dialog
              = GTK_WINDOW (g_list_model_get_item (windows, i));
          if (gtk_window_get_transient_for (dialog) == d.window ()
              && button (GTK_WIDGET (dialog), "merge"))
            question = GTK_WIDGET (dialog);
        }
      check (question && button (question, "merge"));
      return question;
    };
  click (move (), "cancel");
  check (read_facts (store, ids.front ()) == before);
  click (move (), "merge");
  check (read_facts (store, ids.front ()).tags
         == std::set<std::string>{ "water", "water|bay" });
  check (d.run ("catalog/undo") && read_facts (store, ids.front ()) == before);
  const auto file = paths.output / "keywords.txt";
  std::ofstream (file) << "[people]\n\tfriend\n\t\t{buddy}\n";
  const auto choose = [&] (const char *action, const char *title,
                           const std::filesystem::path &path)
    {
      click (panel, action);
      wait ([&] { return window (title); });
      auto *chooser = window (title);
      gtk_test_widget_wait_for_draw (GTK_WIDGET (chooser));
      send (std::format (
          "search --onlyvisible --name '^{}$' windowfocus --sync key ctrl+l",
          title));
      wait ([&] { return GTK_IS_EDITABLE (gtk_window_get_focus (chooser)); });
      gtk_editable_set_text (GTK_EDITABLE (gtk_window_get_focus (chooser)),
                             path.c_str ());
      int status;
      check (g_spawn_command_line_sync ("xdotool key Return", nullptr, nullptr,
                                        &status, nullptr)
             && status == 0);
      wait ([&] { return !window (title); });
    };
  choose ("import...", "select a keyword file", file);
  wait ([&] { return !d.busy () && list_tags (store).size () == 5; });
  check (list_tags (store)[1].tag
         == tag_definition{ "people|friend", false, false, { "buddy" } });
  const auto output = paths.output / "saved.txt";
  choose ("export...", "select file to export to", output);
  wait ([&] { return !d.busy () && std::filesystem::exists (output); });
  check (read_keywords (output)
         == std::vector<tag_definition>{
             { "people", true },
             { "people|friend", false, false, { "buddy" } },
             { "places" },
             { "places|bay" },
             { "water" } });
  check (d.run ("catalog/undo") && list_tags (store).size () == 3);
  d.panels ().update ();
  auto *attached
      = find (panel, [] (GtkWidget *w)
                { return !g_strcmp0 (gtk_widget_get_name (w), "attached"); });
  check (attached);
  auto *selected = GTK_SINGLE_SELECTION (
      gtk_list_view_get_model (GTK_LIST_VIEW (attached)));
  gtk_single_selection_set_selected (selected, 0);
  check (gtk_widget_is_sensitive (button (panel, "detach")));
  click (panel, "detach");
  check (!read_facts (store, ids.front ()).tags.contains ("places"));
  check (d.run ("catalog/undo") && read_facts (store, ids.front ()) == before);
  gtk_editable_set_text (input, "orphan");
  d.panels ().expand ("tagging", false);
  wait ([&] { return !gtk_widget_get_mapped (panel); });
  g_signal_emit_by_name (input, "activate");
  check (read_facts (store, ids.front ()) == before);
  wait ([&] { return !d.busy (); });
}
