/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/presets.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
GtkWidget *
_dialog (const char *title)
{
  wait ([&] { return window (title); });
  return GTK_WIDGET (window (title));
}

GtkEditable *
_entry (GtkWidget *dialog, const char *label)
{
  auto *entry = find (
      dialog,
      [label] (GtkWidget *w)
        {
          return GTK_IS_ENTRY (w)
                 && !g_strcmp0 (gtk_entry_get_placeholder_text (GTK_ENTRY (w)),
                                label);
        });
  check (entry);
  return GTK_EDITABLE (entry);
}

GtkCheckButton *
_check (GtkWidget *panel, const char *name)
{
  auto *option = find (
      panel,
      [name] (GtkWidget *w)
        {
          return GTK_IS_CHECK_BUTTON (w)
                 && !g_strcmp0 (
                     gtk_check_button_get_label (GTK_CHECK_BUTTON (w)), name);
        });
  check (option);
  return GTK_CHECK_BUTTON (option);
}

GtkListBoxRow *
_row (GtkListBox *list, const char *name)
{
  auto *label = find (GTK_WIDGET (list),
                      [name] (GtkWidget *w)
                        {
                          return GTK_IS_LABEL (w)
                                 && !g_strcmp0 (
                                     gtk_label_get_text (GTK_LABEL (w)), name);
                        });
  return label ? GTK_LIST_BOX_ROW (
                     gtk_widget_get_ancestor (label, GTK_TYPE_LIST_BOX_ROW))
               : nullptr;
}

void
_choose (const char *title, const std::filesystem::path &path,
         std::source_location site = std::source_location::current ())
{
  auto *dialog = GTK_WINDOW (_dialog (title));
  gtk_test_widget_wait_for_draw (GTK_WIDGET (dialog));
  const auto send = [] (const std::string &command)
    {
      int status;
      check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                        &status, nullptr)
             && !status);
    };
  send (std::format (
      "xdotool search --onlyvisible --name '^{}$' windowfocus --sync", title));
  wait ([&] { return gtk_window_is_active (dialog); });
  run_for (.18);
  send ("xdotool key ctrl+l");
  wait ([&] { return GTK_IS_EDITABLE (gtk_window_get_focus (dialog)); });
  gtk_editable_set_text (GTK_EDITABLE (gtk_window_get_focus (dialog)),
                         path.c_str ());
  run_for (.2);
  send ("xdotool key Return");
  wait ([&] { return !window (title); }, 5, site);
}

void
_select (desk &d, version_id id)
{
  wait ([&] { return !d.busy (); });
  check (d.browse ().select ({ d.browse ().generation (), id }));
}

void
_styles (desk &d, version_id id, const std::filesystem::path &folder)
{
  for (const auto &[name, ev] :
       { std::pair{ "amber", 1.f }, std::pair{ "blue", -2.f } })
    save_style (d.store (), name,
                checked (validate_fragment (
                    { { { { 1 }, exposure_settings{ ev } } }, {} })));
  _select (d, id);
  check (d.panels ().reveal ("styles"));
  auto *panel = d.panels ().widget ("styles");
  wait ([&] { return button (panel, "create..."); });
  auto *list = GTK_LIST_BOX (
      find (panel, [] (GtkWidget *w) { return GTK_IS_LIST_BOX (w); }));
  check (list);
  wait ([&] { return _row (list, "blue"); });
  gtk_list_box_select_row (list, _row (list, "blue"));
  gtk_list_box_select_row (list, _row (list, "amber"));
  check (gtk_list_box_row_is_selected (_row (list, "blue")));
  check (gtk_widget_get_has_tooltip (GTK_WIDGET (_row (list, "amber"))));
  click (panel, "apply");
  const auto before = read_document (d.store (), id);
  check (before.root->stack.size () == 2
         && before.root->stack.front ().params.get ("ev") == 1
         && before.root->stack.back ().params.get ("ev") == -2);
  check (d.run ("catalog/undo")
         && read_document (d.store (), id).root->stack.empty ());
  check (d.run ("catalog/redo")
         && find_version (d.store (), id)->head == before.version.head);
  wait ([&] { return !d.busy (); });
  auto *copy = _check (panel, "create duplicate");
  gtk_check_button_set_active (copy, true);
  click (panel, "apply");
  auto versions = source_versions (d.store (), before.version.source);
  check (versions.size () == 3
         && find_version (d.store (), id)->head == before.version.head);
  check (read_document (d.store (), versions.at (1))
             .root->stack.back ()
             .params.get ("ev")
         == 1);
  check (read_document (d.store (), versions.at (2))
             .root->stack.back ()
             .params.get ("ev")
         == -2);
  check (d.run ("catalog/undo")
         && source_versions (d.store (), before.version.source).size () == 1);
  gtk_check_button_set_active (copy, false);
  wait ([&] { return !d.busy (); });

  click (panel, "edit...");
  auto *edit = _dialog ("edit style");
  auto *name = _entry (edit, "style name");
  check (!g_strcmp0 (gtk_editable_get_text (name), "amber"));
  gtk_editable_set_text (name, "tones|warm");
  click (edit, "save");
  edit = _dialog ("edit style");
  name = _entry (edit, "style name");
  check (!g_strcmp0 (gtk_editable_get_text (name), "blue"));
  gtk_check_button_set_active (_check (edit, "create duplicate"), true);
  gtk_editable_set_text (name, "tones|cool");
  click (edit, "save");
  wait (
      [&]
        { return !d.busy () && _row (list, "warm") && _row (list, "cool"); });
  check (style_names (d.store ())
         == std::vector<std::string>{ "blue", "tones|cool", "tones|warm" });
  check (gtk_list_box_row_is_selected (_row (list, "warm"))
         && gtk_list_box_row_is_selected (_row (list, "cool")));
  click (panel, "remove");
  click (_dialog ("delete style?"), "no");
  check (style_names (d.store ()).size () == 3);
  click (panel, "export...");
  _choose ("export", folder);
  const auto warm = folder / "tones_warm.dtstyle2";
  const auto cool = folder / "tones_cool.dtstyle2";
  wait (
      [&]
        {
          return std::filesystem::exists (cool)
                 && std::filesystem::exists (warm);
        });
  const auto original = load_style (d.store (), "tones|warm");
  const auto other = load_style (d.store (), "tones|cool");
  save_style (d.store (), "tones|warm", other.fragment, {}, {}, "tones|warm");
  for (auto answer : { "skip", "cancel", "overwrite" })
    {
      click (panel, "import...");
      _choose ("import", warm);
      click (_dialog ("replace recipe?"), answer);
      wait ([&] { return !window ("replace recipe?") && !d.busy (); });
      const auto current = load_style (d.store (), "tones|warm");
      check (*current.fragment
             == *(std::string_view (answer) == "overwrite" ? original : other)
                     .fragment);
    }
  click (panel, "remove");
  click (_dialog ("delete style?"), "yes");
  wait (
      [&]
        {
          return !d.busy ()
                 && style_names (d.store ())
                        == std::vector<std::string>{ "blue" };
        });
  for (const auto &path : { warm, cool })
    {
      click (panel, "import...");
      _choose ("import", path);
    }
  wait ([&] { return !d.busy () && style_names (d.store ()).size () == 3; });
  gtk_check_button_set_active (_check (panel, "hide preview"), true);
}

void
_history (desk &d, version_id from, version_id to)
{
  _select (d, from);
  check (d.panels ().reveal ("copy_history"));
  auto *panel = d.panels ().widget ("copy_history");
  wait ([&] { return button (panel, "compress history"); });
  const auto old = read_document (d.store (), from);
  click (panel, "compress history");
  const auto compact = read_document (d.store (), from);
  check (*old.root == *compact.root
         && old.version.head != compact.version.head);
  check (d.run ("catalog/undo")
         && find_version (d.store (), from)->head == old.version.head);
  wait ([&] { return !d.busy (); });
  check (d.shortcut (GDK_KEY_c,
                     GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK)));
  auto *parts = _dialog ("select parts to copy");
  auto *first = _check (parts, "exposure");
  check (!gtk_check_button_get_active (first));
  click (parts, "select all");
  check (gtk_check_button_get_active (first));
  click (parts, "select none");
  gtk_check_button_set_active (first, true);
  click (parts, "ok");
  _select (d, to);
  const auto read = [&] { return read_document (d.store (), to).root; };
  check (d.shortcut (GDK_KEY_v, GDK_CONTROL_MASK));
  check (read ()->stack.size () == 1);
  wait ([&] { return !d.busy (); });
  click (panel, "selective paste...");
  click (_dialog ("select parts to paste"), "cancel");
  check (read ()->stack.size () == 1);
  click (panel, "selective paste...");
  parts = _dialog ("select parts to paste");
  click (parts, "select all");
  click (parts, "append");
  check (read ()->stack.size () == 3);
  wait ([&] { return !d.busy (); });
  click (panel, "selective paste...");
  click (_dialog ("select parts to paste"), "overwrite");
  check (read ()->stack.size () == 2);
  check (d.run ("catalog/undo") && read ()->stack.size () == 3);
  wait ([&] { return !d.busy (); });
}

void
_presets (desk &d, version_id id, const std::filesystem::path &folder)
{
  check (d.open (id));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  auto image = d.editor ()->current ();
  auto &doc = image->document;
  const auto before = doc.editor.current ();
  const auto target = before->stack.front ().id;
  auto *panels = d.editor ()->panels ();
  panels->focus (target);
  wait ([&] { return gtk_widget_get_mapped (panels->control (target)); });
  const auto menu = [&] (const char *label)
    {
      auto *popup = panels->menu (target);
      check (popup && activate_preset (popup, label));
      wait ([&] { return !panels->loading_recipe (); });
    };
  menu ("store new preset...");
  auto *dialog = _dialog ("edit preset");
  gtk_editable_set_text (_entry (dialog, "preset name"), "light");
  gtk_editable_set_text (_entry (dialog, "priority"), "2.5");
  click (dialog, "save");
  check (window ("edit preset")
         && preset_names (d.store (), "exposure").empty ());
  gtk_editable_set_text (_entry (dialog, "priority"), "2");
  click (dialog, "save");
  wait ([&] { return !panels->loading_recipe (); });
  check (recipe_settings (d.store (), "exposure", "light").rank == 2);
  menu ("edit this preset...");
  dialog = _dialog ("edit preset");
  gtk_editable_set_text (_entry (dialog, "description"), "morning");
  click (dialog, "save");
  menu ("edit this preset...");
  dialog = _dialog ("edit preset");
  click (dialog, "export...");
  _choose ("export", folder);
  wait (
      [&]
        {
          return std::filesystem::exists (folder / "exposure_light.dtpreset2");
        });
  click (dialog, "delete");
  click (_dialog ("delete preset?"), "no");
  click (dialog, "cancel");
  check (recipe_settings (d.store (), "exposure", "light").description
         == "morning");
  check (
      image->actions.send (doc.editor.id (),
                           replace_settings{ target, exposure_settings{ 3 } })
      == action_result::changed);
  const auto changed = doc.editor.current ();
  menu ("light");
  check (doc.editor.current ()->stack.front ().params.get ("ev") == 1);
  check (image->actions.send (doc.editor.id (), undo{})
             == action_result::changed
         && doc.editor.current () == changed);
  menu ("update preset light");
  click (_dialog ("update preset?"), "yes");
  wait ([&] { return !panels->loading_recipe (); });
  check (load_preset (d.store (), "exposure", "light").values.get ("ev") == 3);
  menu ("delete this preset");
  click (_dialog ("delete preset?"), "yes");
  wait ([&] { return !panels->loading_recipe (); });
  check (preset_names (d.store (), "exposure").empty ());
  check (image->actions.send (doc.editor.id (), undo{})
             == action_result::changed
         && doc.editor.current () == before);
  check (d.run ("preferences"));
  auto *preferences = _dialog ("preferences");
  auto *search
      = find (preferences,
              [] (GtkWidget *w)
                {
                  return GTK_IS_SEARCH_ENTRY (w)
                         && !g_strcmp0 (gtk_search_entry_get_placeholder_text (
                                            GTK_SEARCH_ENTRY (w)),
                                        "search presets list");
                });
  check (search);
  auto *section = gtk_widget_get_parent (search);
  click (section, "import...");
  _choose ("import", folder / "exposure_light.dtpreset2");
  wait ([&] { return !preset_names (d.store (), "exposure").empty (); });
  gtk_editable_set_text (GTK_EDITABLE (search), "light");
  auto *list = GTK_LIST_BOX (
      find (section, [] (GtkWidget *w) { return GTK_IS_LIST_BOX (w); }));
  wait ([&] { return _row (list, "exposure - light - morning"); });
  gtk_list_box_select_row (list, _row (list, "exposure - light - morning"));
  click (section, "edit...");
  dialog = _dialog ("edit preset");
  gtk_editable_set_text (_entry (dialog, "preset name"), "evening");
  click (dialog, "save");
  click (preferences, "apply");
  check (d.show ("lighttable"));
  wait ([&] { return !d.busy () && d.view () == "lighttable"; });
}
}

int
main ()
{
  cases::profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.styles", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  std::vector<version_id> ids;
  {
    cases::desktop d (app, paths.database);
    const auto a = paths.output / "first.tif", b = paths.output / "second.tif";
    write_chart (a, 1);
    write_chart (b, 2);
    ids = import_photos (d.store (), d.events (),
                         std::array{ prepare_import (a), prepare_import (b) });
    wait ([&] { return d.browse ().size () == 2; });
    _styles (d, ids.front (), paths.output);
    _history (d, ids.front (), ids.back ());
    _presets (d, ids.front (), paths.output);
    d.settings ().save ();
  }
  {
    cases::desktop d (app, paths.database);
    wait ([&] { return !d.busy () && d.browse ().size () == 2; });
    check (d.panels ().reveal ("styles"));
    auto *panel = d.panels ().widget ("styles");
    wait ([&] { return button (panel, "create..."); });
    check (gtk_check_button_get_active (_check (panel, "hide preview")));
    check (style_names (d.store ()).size () == 3);
    check (load_preset (d.store (), "exposure", "evening").values.get ("ev")
           == 1);
    check (recipe_settings (d.store (), "exposure", "evening").description
           == "morning");
    check (read_document (d.store (), ids.front ()).root->stack.size () == 2);
    check (read_document (d.store (), ids.back ()).root->stack.size () == 3);
    _select (d, ids.front ());
    const auto before = read_document (d.store (), ids.front ());
    check (d.run ("copy_history/write"));
    _choose ("write snapshots", paths.output);
    const auto snapshot
        = paths.output
          / std::format ("first.tif-{}.dtsnapshot", ids.front ().value);
    wait ([&] { return !d.busy () && std::filesystem::exists (snapshot); });
    _select (d, ids.back ());
    const auto other = find_version (d.store (), ids.back ())->head;
    check (d.run ("copy_history/load"));
    _choose ("import snapshot as a new version", snapshot);
    const auto versions
        = [&] { return source_versions (d.store (), before.version.source); };
    wait ([&] { return !d.busy () && versions ().size () == 2; });
    check (*read_document (d.store (), versions ().back ()).root
           == *before.root);
    check (find_version (d.store (), ids.front ())->head
           == before.version.head);
    check (find_version (d.store (), ids.back ())->head == other);
  }
}
