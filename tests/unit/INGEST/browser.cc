/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/local_copy.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences.hpp"
#include "ui/libs/file_jobs.hpp"

#include <format>
#include <latch>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

static GtkWidget *
_field (GtkWidget *root, const char *title)
{
  auto *label = find (
      root,
      [&] (GtkWidget *w)
        {
          return GTK_IS_LABEL (w)
                 && !g_strcmp0 (title, gtk_label_get_text (GTK_LABEL (w)))
                 && gtk_label_get_mnemonic_widget (GTK_LABEL (w));
        });
  check (label);
  return gtk_label_get_mnemonic_widget (GTK_LABEL (label));
}

static void
_set (GtkWidget *root, const char *key, const char *value)
{
  gtk_editable_set_text (GTK_EDITABLE (_field (root, key)), value);
}

static void
_expand (GtkWidget *root, const char *title)
{
  auto *expander
      = find (root,
              [&] (GtkWidget *w)
                {
                  return GTK_IS_EXPANDER (w)
                         && !g_strcmp0 (
                             title, gtk_expander_get_label (GTK_EXPANDER (w)));
                });
  check (expander);
  gtk_expander_set_expanded (GTK_EXPANDER (expander), true);
}

static GtkCheckButton *
_toggle (GtkWidget *root, const char *title)
{
  auto *toggle
      = find (root,
              [&] (GtkWidget *w)
                {
                  return GTK_IS_CHECK_BUTTON (w)
                         && !g_strcmp0 (title, gtk_check_button_get_label (
                                                   GTK_CHECK_BUTTON (w)));
                });
  check (toggle);
  return GTK_CHECK_BUTTON (toggle);
}

static bool
_contains (GtkWidget *root, const char *value)
{
  return find (root,
               [&] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w)
                          && !g_strcmp0 (value,
                                         gtk_label_get_text (GTK_LABEL (w)));
                 });
}

static void
_parameters (desktop &d)
{
  check (import_defaults (d.settings ()).rating.initial == 1);
  d.settings ().set_text ("plugins/lighttable/metadata", "fields",
                          "[('description','comment',true,false), "
                          "('creator','creator',true,true), "
                          "('publisher','hidden',false,false)]");
  d.settings ().set_text ("import", "title", "literal $(FILE_NAME)");
  define_tags (d.store (), d.events (), std::array{ tag_definition{ "sky" } });
  const auto id = list_tags (d.store ()).at (0).id;
  save_setting (d.store (), "tagging", "outdoors", std::format ("[{}]", id));
  check (d.panels ().reveal ("import"));
  auto *panel = d.panels ().widget ("import");
  _expand (panel, "parameters");
  auto *comment = _field (panel, "comment");
  check (gtk_widget_is_visible (comment)
         && !gtk_widget_is_sensitive (comment));
  auto *allow = _toggle (panel, "import tags from XMP");
  check (gtk_widget_is_sensitive (GTK_WIDGET (allow)));
  gtk_check_button_set_active (allow, false);
  check (!import_defaults (d.settings ()).import_tags);
  gtk_check_button_set_active (allow, true);
  gtk_spin_button_set_value (
      GTK_SPIN_BUTTON (_field (panel, "initial rating")), 0);
  gtk_check_button_set_active (_toggle (panel, "apply metadata"), true);
  check (gtk_widget_is_sensitive (comment) && !_contains (panel, "hidden"));
  _set (panel, "comment", "quiet");
  _set (panel, "title", "frame $(FILE_NAME)");
  _set (panel, "creator", "Élodie & <Alex>");
  _set (panel, "notes", "$(JOBCODE) $(YEAR) $(SEQUENCE) $(CREATOR-anon)");
  _set (panel, "version name", "$(EXIF.MODEL)");
  auto *keyword = GTK_DROP_DOWN (_field (panel, "tag presets"));
  gtk_drop_down_set_selected (keyword, 1);
  check (import_defaults (d.settings ()).tags
         == std::set<std::string>{ "sky" });
  auto *tags = _field (panel, "tags");
  _set (panel, "tags", "sky, land|river");
  d.panels ().update ();
  check (tags == _field (panel, "tags"));
  auto *pick = GTK_DROP_DOWN (_field (panel, "metadata presets"));
  auto *items = GTK_STRING_LIST (gtk_drop_down_get_model (pick));
  for (guint n = 0; n < g_list_model_get_n_items (G_LIST_MODEL (items)); ++n)
    if (!g_strcmp0 ("CC BY", gtk_string_list_get_string (items, n)))
      gtk_drop_down_set_selected (pick, n);
  const auto options = import_defaults (d.settings ());
  check (options.rating.initial == 0
         && options.metadata.at ("description") == "quiet");
  check (options.metadata.at ("rights")
         == "Creative Commons Attribution (CC BY)");
  check (options.tags == std::set<std::string>{ "land|river", "sky" });
  check (!options.metadata.contains ("title"));
  auto *row = gtk_widget_get_parent (_field (panel, "title"));
  auto *include = GTK_CHECK_BUTTON (gtk_widget_get_last_child (row));
  gtk_check_button_set_active (include, false);
  const auto excluded = import_defaults (d.settings ());
  check (excluded.formulas.at ("title") == "frame $(FILE_NAME)"
         && excluded.metadata.at ("title").empty ());
  auto *apply = _toggle (panel, "apply metadata");
  gtk_check_button_set_active (apply, false);
  const auto disabled = import_defaults (d.settings ());
  check (!gtk_widget_is_sensitive (comment) && disabled.tags.empty ()
         && disabled.formulas.empty ()
         && disabled.metadata.at ("title").empty ());
  gtk_check_button_set_active (include, true);
  check (import_defaults (d.settings ()).metadata.at ("title")
         == "literal $(FILE_NAME)");
  gtk_check_button_set_active (apply, true);
  const auto layout
      = d.settings ().text ("plugins/lighttable/metadata", "fields");
  d.settings ().set_text (
      "plugins/lighttable/metadata", "fields",
      "[('title','title',false,false), ('creator','creator',false,true)]");
  const auto hidden = import_defaults (d.settings ());
  check (!hidden.formulas.contains ("title")
         && !hidden.metadata.contains ("creator"));
  d.settings ().set_text ("plugins/lighttable/metadata", "fields", layout);
  const auto choose = [&] (const char *command)
    {
      auto *toggle = button (GTK_WIDGET (d.window ()), "import");
      check (toggle);
      auto *header = gtk_widget_get_parent (gtk_widget_get_parent (toggle));
      auto *more = gtk_widget_get_last_child (header);
      g_signal_emit_by_name (more, "clicked");
      auto *popup
          = find (more, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
      check (popup && activate_preset (GTK_POPOVER (popup), command));
    };
  choose ("store new preset...");
  wait ([] { return window ("edit preset"); });
  auto *dialog = GTK_WIDGET (window ("edit preset"));
  auto *entry = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), "travel");
  click (dialog, "save");
  choose ("reset");
  check (import_defaults (d.settings ()).rating.initial == 1);
  choose ("travel");
  const auto restored = import_defaults (d.settings ());
  check (restored.rating.initial == 0 && restored.tags == options.tags
         && restored.metadata == options.metadata
         && restored.formulas == options.formulas);
}

static void
_copy (desktop &d, const cases::profile &paths, const fs::path &card)
{
  const auto a = card / "photo.tif";
  write_chart (a);
  d.settings ().set_text ("ui_last", "import_last_directory", card.string ());
  check (d.run ("import/copy"));
  wait ([] { return window ("import base directory"); });
  click (GTK_WIDGET (window ("import base directory")), "understood & done");
  wait ([] { return window ("copy & import"); });
  auto *dialog = GTK_WIDGET (window ("copy & import"));
  wait ([&] { return _contains (dialog, "1 image out of 1 selected"); });
  click (dialog, "select none");
  check (!gtk_widget_get_sensitive (button (dialog, "copy & import")));
  click (dialog, "select new");
  click (dialog, "thumbnails");
  wait (
      [&]
        {
          return find (dialog,
                       [] (GtkWidget *w)
                         {
                           return GTK_IS_PICTURE (w)
                                  && gtk_picture_get_paintable (
                                      GTK_PICTURE (w));
                         });
        });
  _expand (dialog, "naming rules");
  _set (dialog, "base filmroll's directory", paths.output.c_str ());
  _set (dialog, "override today's date", "wrong");
  _set (dialog, "import job", "river");
  click (dialog, "copy & import");
  check (_contains (dialog, "invalid override date/time format")
         && fs::is_empty (paths.output));
  _set (dialog, "override today's date", "2024:02:29");
  click (dialog, "copy & import");
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (!window ("copy & import"));
  const auto file = paths.output / "20240229_river/20240229_0001.tif";
  check (pinned_source::read (file) == pinned_source::read (a));
  auto facts = read_facts (d.store (), d.browse ().page (0, 1).cell (0).id);
  check (facts.rating == 0 && facts.tags.contains ("sky")
         && facts.metadata.at ("description") == "quiet");
  check (facts.metadata.at ("title") == "frame 20240229_0001");
  check (facts.metadata.at ("creator") == "Élodie & <Alex>"
         && facts.metadata.at ("notes") == "import 2024 0000 anon"
         && facts.metadata.at ("version_name") == "$(EXIF.MODEL)");
  fs::rename (a, card / "moved.tif");
  check (d.run ("import/copy"));
  wait ([] { return window ("copy & import"); });
  dialog = GTK_WIDGET (window ("copy & import"));
  wait ([&] { return _contains (dialog, "0 images out of 1 selected"); });
  check (!gtk_widget_get_sensitive (button (dialog, "copy & import")));
  click (dialog, "select all");
  check (gtk_widget_get_sensitive (button (dialog, "copy & import")));
  click (dialog, "select new");
  check (!gtk_widget_get_sensitive (button (dialog, "copy & import")));
  click (dialog, "cancel");
}

static void
_many (desktop &d, const fs::path &card)
{
  for (int n = 1; n < 2000; ++n)
    fs::create_hard_link (card / "moved.tif",
                          card / std::format ("{}.tif", n));
  std::latch ready (3), proceed (1);
  for (int i = 0; i < 3; ++i)
    check (bool (d.workers ().submit (
        [&] (std::stop_token)
          {
            ready.count_down ();
            proceed.wait ();
          })));
  ready.wait ();
  check (d.run ("import"));
  wait ([] { return window ("add to library"); });
  auto *dialog = GTK_WIDGET (window ("add to library"));
  check (_contains (dialog, "loading images..."));
  click (dialog, "cancel");
  check (d.run ("import"));
  wait ([] { return window ("add to library"); });
  dialog = GTK_WIDGET (window ("add to library"));
  proceed.count_down ();
  wait ([&] { return _contains (dialog, "0 images out of 2000 selected"); },
        15);
  click (dialog, "select all");
  check (_contains (dialog, "2000 images out of 2000 selected"));
  click (dialog, "cancel");
}

static void
_refresh (desktop &d, const cases::profile &paths)
{
  const auto id = d.browse ().page (0, 1).cell (0).id;
  auto &store = d.store ();
  const auto old = find_version (store, id).value ();
  const auto file = version_location (store, id).value ();
  const auto other = duplicate_version (store, d.events (), id);
  change_facts (store, d.events (), std::array{ id }, { .rating = 4 });
  make_local_copy (store, d.events (), old.source);
  write_chart (file, 3);
  check (d.browse ().select ({ d.browse ().generation (), id }));
  check (d.run ("image/refresh"));
  GtkWidget *offer = nullptr;
  wait (
      [&]
        {
          auto *windows = gtk_window_get_toplevels ();
          for (guint i = 0; i < g_list_model_get_n_items (windows); ++i)
            {
              g_autoptr (GtkWindow) w
                  = GTK_WINDOW (g_list_model_get_item (windows, i));
              if (gtk_window_get_transient_for (w) == d.window ())
                if ((offer = button (GTK_WIDGET (w), "copy & import...")))
                  return true;
            }
          return false;
        });
  g_signal_emit_by_name (offer, "clicked");
  wait ([] { return window ("copy & import"); });
  auto *dialog = GTK_WIDGET (window ("copy & import"));
  wait ([&] { return _contains (dialog, "1 image out of 1 selected"); });
  _expand (dialog, "naming rules");
  _set (dialog, "override today's date", "2024:02:29");
  click (dialog, "copy & import");
  wait ([&] { return !d.busy (); });
  const auto copied = paths.output / "20240229_river/20240229_0002.tif";
  const auto replacement = pinned_source::read (file).value ();
  check (replacement.id () != old.source
         && pinned_source::read (copied) == replacement);
  const auto imported = source_versions (store, replacement.id ());
  check (imported.size () == 1);
  check (read_facts (store, imported.front ()).metadata.at ("title")
         == "frame 20240229_0002");
  check (source_versions (store, old.source) == std::vector{ id, other });
  check (find_version (store, id)->head == old.head
         && read_facts (store, id).rating == 4);
  check (
      std::get<resolved_source> (resolve_source (store, old.source)).offline);
  check (recover_file_ops (store, d.events ()).empty ());
  wait ([&] { return !d.busy (); });
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.ingest", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto card = paths.home / "card";
  fs::create_directory (card);
  desktop d (app, paths.database);
  wait (
      [&]
        {
          return gtk_widget_get_mapped (GTK_WIDGET (d.window ()))
                 && !d.busy ();
        });
  _parameters (d);
  _copy (d, paths, card);
  _many (d, card);
  _refresh (d, paths);
  d.settings ().save ();
  settings_store reopened (d.settings ().file ());
  check (import_defaults (reopened).rating.initial == 0);
}
