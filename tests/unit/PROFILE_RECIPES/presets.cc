/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/presets.hpp"
#include "codecs/input.h"
#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/panels/color_boundary.hpp"

#include <format>
#include <fstream>
#include <sqlite3.h>

using namespace dt;
using namespace dt::cases;

namespace
{
constexpr auto store_new = "store new preset...",
               edit_this = "edit this preset...", erase = "delete this preset",
               manage = "manage presets...";
constexpr auto defaults_label
    = "reset all module parameters to their default values",
    auto_label = "auto apply this preset to matching images",
    filter_label = "only show this preset for matching images";
const color_change narrow{ .working = DT_COLORSPACE_LIN_REC709 },
    adobe{ .output = output_color{ { DT_COLORSPACE_ADOBERGB, "",
                                     DT_INTENT_PERCEPTUAL, 0, 203 } } };
const recipe_options automatic{ .automatic = true };
const recipe_options hidden{ .automatic = true,
                             .matching_only = true,
                             .rank = 10,
                             .conditions = { { "model", "other" } } };

GtkWidget *
_dialog (const char *title = "edit preset")
{
  wait ([&] { return window (title); });
  return GTK_WIDGET (window (title));
}

GtkEditable *
_entry (GtkWidget *dialog, const char *name)
{
  auto *entry = find (
      dialog,
      [name] (GtkWidget *w)
        {
          return GTK_IS_ENTRY (w)
                 && !g_strcmp0 (gtk_entry_get_placeholder_text (GTK_ENTRY (w)),
                                name);
        });
  check (entry);
  return GTK_EDITABLE (entry);
}

GtkCheckButton *
_option (GtkWidget *dialog, const char *name)
{
  auto *option = find (
      dialog,
      [name] (GtkWidget *w)
        {
          return GTK_IS_CHECK_BUTTON (w)
                 && !g_strcmp0 (
                     gtk_check_button_get_label (GTK_CHECK_BUTTON (w)), name);
        });
  check (option);
  return GTK_CHECK_BUTTON (option);
}

GtkWidget *
_label (GtkWidget *parent, std::string_view text)
{
  return find (parent,
               [text] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w)
                          && gtk_label_get_text (GTK_LABEL (w)) == text;
                 });
}

void
_expect (GtkPopover *popup, std::initializer_list<std::string_view> commands,
         std::string_view selected = {}, const char *choose = nullptr,
         std::source_location at = std::source_location::current ())
{
  check (popup, at);
  wait_presets (popup);
  auto *menu = GTK_WIDGET (popup);
  gtk_test_widget_wait_for_draw (menu);
  const auto listed
      = [&] (std::string_view name) { return _label (menu, name) != nullptr; };
  for (auto name : commands)
    if (!listed (name))
      g_error ("missing %s at %u", std::string (name).c_str (), at.line ());
  for (auto name :
       { store_new, edit_this, erase, manage, "update preset local" })
    check (listed (name) == std::ranges::contains (commands, name), at);
  if (!selected.empty ())
    {
      auto *row = _label (menu, selected);
      check (row
                 && find (gtk_widget_get_parent (row),
                          [] (GtkWidget *w)
                            {
                              return gtk_widget_get_state_flags (w)
                                     & GTK_STATE_FLAG_CHECKED;
                            }),
             at);
    }
  if (choose)
    check (activate_preset (popup, choose), at);
  else
    gtk_popover_popdown (popup);
}

void
_choose (panel_stack &panels, const color_panel &panel, const char *name,
         std::source_location at = std::source_location::current ())
{
  auto *menu = panels.menu (panel);
  check (menu && activate_preset (menu, name), at);
  wait ([&] { return !panels.loading_recipe (); });
}

void
_press (desktop &d, const color_panel &panel, const char *events)
{
  auto *page = d.editor ()->page (panel_page::modules);
  auto *label = _label (page, panel.label);
  check (label);
  auto *title = gtk_widget_get_ancestor (label, GTK_TYPE_TOGGLE_BUTTON);
  auto *button
      = find (gtk_widget_get_parent (title),
              [events] (GtkWidget *w)
                {
                  const auto *tip = gtk_widget_get_tooltip_text (w);
                  return tip
                         && std::string_view (tip).starts_with (
                             std::string_view (events).starts_with ("keydown")
                                 ? "reset parameters"
                                 : "presets");
                });
  check (button && gtk_widget_get_mapped (button));
  gtk_test_widget_wait_for_draw (button);
  auto *root = GTK_WIDGET (d.window ());
  graphene_rect_t rect;
  check (gtk_widget_compute_bounds (button, root, &rect));
  const auto x = rect.origin.x + rect.size.width / 2,
             y = rect.origin.y + rect.size.height / 2;
  auto *hit = gtk_widget_pick (root, x, y, GTK_PICK_DEFAULT);
  check (hit && (hit == button || gtk_widget_is_ancestor (hit, button)));
  const int scale = gtk_widget_get_scale_factor (button);
  send (std::format (
      "windowfocus --sync mousemove --window %1 {} {} {} mousemove 20 20",
      int (scale * x), int (scale * y), events));
  run_for (.08);
  wait ([&] { return !d.busy (); });
}

void
_ctrl (desktop &d, const color_panel &panel)
{
  _press (d, panel, "keydown Control_L click 1 keyup Control_L");
}

void
_commands (desktop &d, const color_panel &panel)
{
  auto &store = d.store ();
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  const auto image = room.current ();
  auto &editor = image->document.editor;
  const auto original = editor.current ();
  const auto change = &panel == &input_colors ? narrow : adobe;
  check (panels.focus (panel));
  check (image->actions.send (editor.id (), set_colors{ change })
         == action_result::changed);
  const auto changed = editor.current ();
  _expect (panels.menu (panel), { store_new }, {}, store_new);
  auto *dialog = _dialog ();
  gtk_editable_set_text (_entry (dialog, "preset name"), "local");
  gtk_check_button_set_active (_option (dialog, auto_label), true);
  click (dialog, "save");
  wait ([&] { return !panels.loading_recipe (); });
  check (recipe_settings (store, panel.name, "local") == automatic);
  _expect (panels.menu (panel), { "local", edit_this, erase, manage }, "local",
           edit_this);
  dialog = _dialog ();
  gtk_editable_set_text (_entry (dialog, "preset name"), "amber");
  gtk_editable_set_text (_entry (dialog, "description"), "personal");
  click (dialog, "save");
  wait ([&] { return !panels.loading_recipe (); });
  check (editor.current () == changed && panels.reset (panel)
         && *editor.current () == *original);
  _expect (panels.menu (panel),
           { "amber", store_new, "update preset amber", manage }, {},
           "update preset amber");
  click (_dialog ("update preset?"), "no");
  _ctrl (d, panel);
  check (*editor.current () == *changed);
  check (d.run ("undo") && *editor.current () == *original);
  check (panels.focus (panel));
  _choose (panels, panel, "update preset amber");
  click (_dialog ("update preset?"), "yes");
  wait ([&] { return !panels.loading_recipe (); });
  check (recipe_settings (store, panel.name, "amber")
         == recipe_options{ "personal", true });
  _expect (panels.menu (panel),
           { "amber (default)", edit_this, erase, manage }, "amber (default)",
           erase);
  click (_dialog ("delete preset?"), "no");
  check (preset_names (store, panel.name).size () == 1);
  d.settings ().set (ask_delete_preset, false);
  check (image->actions.send (editor.id (), set_colors{ change })
         == action_result::changed);
  _choose (panels, panel, "update preset amber");
  check (!window ("update preset?"));
  _choose (panels, panel, erase);
  check (!window ("delete preset?")
         && preset_names (store, panel.name).empty ());
  d.settings ().set (ask_delete_preset, true);
  check (panels.reset (panel) && *editor.current () == *original);
}

void
_focus (desktop &d)
{
  auto &panels = *d.editor ()->panels ();
  auto &editor = d.editor ()->current ()->document.editor;
  const auto original = editor.current ();
  check (original->working == DT_COLORSPACE_LIN_REC709
         && original->output == adobe.output->target);
  for (const auto *panel : { &input_colors, &output_colors })
    {
      wait ([&] { return !d.busy (); });
      sqlite3 *writer;
      check (sqlite3_open (d.store ().file ().c_str (), &writer) == SQLITE_OK);
      check (
          sqlite3_exec (writer, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr)
          == SQLITE_OK);
      const auto start = g_get_monotonic_time ();
      check (panels.focus (*panel));
      const auto elapsed = g_get_monotonic_time () - start;
      check (panels.loading_recipe ());
      check (sqlite3_exec (writer, "COMMIT", nullptr, nullptr, nullptr)
             == SQLITE_OK);
      sqlite3_close (writer);
      if (elapsed > 300 * G_TIME_SPAN_MILLISECOND)
        g_error ("focusing %s blocked for %ld ms", panel->name,
                 long (elapsed / 1000));
      check (panels.reset (*panel));
      _expect (panels.menu (*panel),
               { "local", store_new, "update preset local", manage });
    }
  check (panels.focus (input_colors));
  _expect (panels.menu (input_colors), { "local", store_new, manage });
  _ctrl (d, input_colors);
  check (editor.current ()->working == original->working
         && editor.current ()->output == edit{}.output);
  check (panels.focus (output_colors));
  _ctrl (d, output_colors);
  check (*editor.current () == *original);
  check (panels.focus (input_colors) && panels.reset (input_colors));
  _choose (panels, input_colors, "update preset local");
  click (_dialog ("update preset?"), "yes");
  wait ([&] { return !panels.loading_recipe (); });
  check (load_color_preset (d.store (), input_color_panel, "local").colors
         == color_change{ .working = DT_COLORSPACE_LIN_REC2020 });
}

void
_held_update (desktop &d, const color_panel &panel, version_id other)
{
  auto &room = *d.editor ();
  const auto id = room.current ()->document.version ().id;
  const auto change = &panel == &input_colors ? narrow : adobe;
  save_color_preset (d.store (), panel.name, "source", { change });
  for (bool leave : { true, false })
    {
      auto &panels = *room.panels ();
      check (panels.focus (panel));
      _choose (panels, panel, "source");
      check (room.save ());
      wait ([&] { return !d.busy (); });
      check (panels.reset (panel));
      const auto current = room.current ()->document.editor.current ();
      auto *menu = panels.menu (panel);
      check (menu);
      wait_presets (menu);
      sqlite3 *writer;
      check (sqlite3_open (d.store ().file ().c_str (), &writer) == SQLITE_OK);
      check (
          sqlite3_exec (writer, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr)
          == SQLITE_OK);
      check (room.save ());
      const auto start = g_get_monotonic_time ();
      check (activate_preset (menu, "update preset source"));
      const auto elapsed = g_get_monotonic_time () - start;
      check (sqlite3_exec (writer, "COMMIT", nullptr, nullptr, nullptr)
             == SQLITE_OK);
      sqlite3_close (writer);
      if (elapsed > 300 * G_TIME_SPAN_MILLISECOND)
        g_error ("updating %s blocked for %ld ms", panel.name,
                 long (elapsed / 1000));
      check (panels.loading_recipe () && !window ("update preset?"));
      if (leave)
        {
          for (auto photo : { other, id })
            {
              check (d.open (photo));
              wait (
                  [&]
                    {
                      return !d.busy ()
                             && room.current ()->document.version ().id
                                    == photo;
                    });
              check (!window ("update preset?"));
            }
          check (load_color_preset (d.store (), panel.name, "source").colors
                 == change);
          continue;
        }
      click (_dialog ("update preset?"), "yes");
      wait ([&] { return !panels.loading_recipe (); });
      check (room.current ()->document.editor.current () == current);
      const bool input = &panel == &input_colors;
      const auto saved = load_color_preset (d.store (), panel.name, "source");
      check (saved.colors
             == (input ? color_change{ .working = default_working }
                       : color_change{ .output
                                       = output_color{ edit{}.output } }));
      const auto label = input ? "source" : "source (default)";
      _expect (panels.menu (panel), { label, edit_this, erase, manage },
               label);
    }
}

void
_failed_focus (desktop &d)
{
  work_queue workers{ 1 };
  auto *window = GTK_WIDGET (d.window ());
  focus_preset (window, d.store (), &workers, [] (catalog_store &)
                  { return recipe_name{ input_color_panel, "valid" }; });
  focus_preset (window, d.store (), &workers,
                [] (catalog_store &) -> recipe_name
                  { throw std::runtime_error ("unavailable catalog"); });
  focus_preset (window, d.store (), &workers,
                [] (catalog_store &) -> recipe_name { throw job_canceled{}; });
  workers.close ();
  focus_preset (window, d.store (), &workers, [] (catalog_store &)
                  { return recipe_name{ output_color_panel, "rejected" }; });
  wait ([&] { return !reading_presets (window); });
  const auto last = last_preset (window);
  check (last.operation == input_color_panel && last.name == "valid");
}

void
_filter (desktop &d, const color_panel &panel)
{
  auto &store = d.store ();
  auto &panels = *d.editor ()->panels ();
  auto &editor = d.editor ()->current ()->document.editor;
  const auto before = editor.current ();
  const auto first = &panel == &input_colors ? narrow : adobe;
  save_color_preset (store, panel.name, "amber", { first }, hidden);
  save_color_preset (store, panel.name, "local", { first }, automatic);
  save_color_preset (store, panel.name, "local copy", { first });
  check (panels.focus (panel));
  auto *menu = panels.menu (panel);
  wait_presets (menu);
  check (menu && !_label (GTK_WIDGET (menu), "amber"));
  check (activate_preset (menu, "local"));
  wait ([&] { return !panels.loading_recipe (); });
  check (*editor.current () == with_colors (*before, first));
  _expect (panels.menu (panel),
           { "local", "local copy", edit_this, erase, manage }, "local",
           edit_this);
  auto *dialog = _dialog ();
  check (!g_strcmp0 (gtk_editable_get_text (_entry (dialog, "preset name")),
                     "local"));
  gtk_editable_set_text (_entry (dialog, "preset name"), "blue");
  click (dialog, "save");
  _expect (panels.menu (panel),
           { "blue", "local copy", edit_this, erase, manage }, "blue");
  const auto identical = editor.current ();
  _press (d, panel, "click 5");
  check (editor.current () == identical);
  _expect (panels.menu (panel),
           { "blue", "local copy", edit_this, erase, manage }, "local copy",
           erase);
  dialog = _dialog ("delete preset?");
  check (_label (dialog, "local copy"));
  click (dialog, "yes");
  _choose (panels, panel, erase);
  dialog = _dialog ("delete preset?");
  check (_label (dialog, "blue"));
  click (dialog, "yes");
  _expect (panels.menu (panel), { store_new, manage });
  _ctrl (d, panel);
  check (*editor.current () == *before);
  _press (d, panel, "click 5");
  check (*editor.current () == *before && shortcut_feedback (d, "no presets"));
  check (preset_names (store, panel.name)
         == std::vector<std::string>{ "amber" });
}

void
_defaults (desktop &d, const color_panel &panel)
{
  auto &store = d.store ();
  auto &panels = *d.editor ()->panels ();
  const auto image = d.editor ()->current ();
  auto &editor = image->document.editor;
  const auto before = editor.current ();
  check (panels.focus (panel));
  const auto change = &panel == &input_colors ? narrow : adobe;
  check (image->actions.send (editor.id (), set_colors{ change })
         == action_result::changed);
  const auto changed = editor.current ();
  _choose (panels, panel, store_new);
  auto *dialog = _dialog ();
  gtk_editable_set_text (_entry (dialog, "preset name"), "local");
  gtk_check_button_set_active (_option (dialog, defaults_label), true);
  gtk_check_button_set_active (_option (dialog, auto_label), true);
  gtk_check_button_set_active (_option (dialog, filter_label), true);
  auto *model = _label (dialog, "model");
  check (model);
  auto *pattern = gtk_widget_get_next_sibling (model);
  check (GTK_IS_ENTRY (pattern));
  gtk_editable_set_text (GTK_EDITABLE (pattern), "Al*");
  click (dialog, "save");
  wait ([&] { return !panels.loading_recipe (); });
  check (editor.current () == changed
         && load_color_preset (store, panel.name, "local").colors
                == color_change{});
  check (recipe_settings (store, panel.name, "local")
         == recipe_options{ "", true, true, 0, { { "model", "Al*" } } });
  _expect (panels.menu (panel),
           { "local (default)", store_new, "update preset local", manage }, {},
           "local (default)");
  wait ([&] { return !panels.loading_recipe (); });
  check (*editor.current () == *before);
  _expect (panels.menu (panel),
           { "local (default)", edit_this, erase, manage }, "local (default)");
  check (d.run ("undo") && editor.current () == changed);
  check (panels.focus (panel));
  _ctrl (d, panel);
  check (*editor.current () == *before);
  check (d.run ("undo") && editor.current () == changed);
  check (panels.focus (panel));
  _press (d, panel, "click 5");
  check (*editor.current () == *before);
}

void
_stale (desktop &d, const color_panel &panel)
{
  auto &store = d.store ();
  auto &panels = *d.editor ()->panels ();
  const auto value = &panel == &input_colors ? narrow : adobe;
  save_color_preset (store, panel.name, "local", { value });
  save_color_preset (store, panel.name, "target", {});
  check (panels.focus (panel));
  _choose (panels, panel, "local");
  _choose (panels, panel, edit_this);
  auto *dialog = _dialog ();
  gtk_editable_set_text (_entry (dialog, "preset name"), "target");
  click (dialog, "save");
  auto *question = _dialog ("overwrite preset?");
  save_color_preset (store, panel.name, "target", {}, { "replacement" },
                     "target");
  click (question, "yes");
  wait ([&] { return !panels.loading_recipe (); });
  check (window ("edit preset") && _label (dialog, "preset has changed")
         && recipe_settings (store, panel.name, "target").description
                == "replacement");
  check (load_color_preset (store, panel.name, "local").colors == value);
  click (dialog, "cancel");
  _choose (panels, panel, erase);
  question = _dialog ("delete preset?");
  save_color_preset (store, panel.name, "local", { value }, { "new" },
                     "local");
  click (question, "yes");
  wait ([&] { return !panels.loading_recipe (); });
  check (recipe_settings (store, panel.name, "local").description == "new");
  _choose (panels, panel, edit_this);
  dialog = _dialog ();
  save_color_preset (store, panel.name, "local", { value }, {}, "local");
  click (dialog, "delete");
  wait ([&] { return !panels.loading_recipe (); });
  check (!window ("delete preset?"));
  click (dialog, "cancel");
  auto *open = panels.menu (panel);
  wait_presets (open);
  save_color_preset (store, panel.name, "local", { value }, hidden, "local");
  check (activate_preset (open, erase));
  wait ([&] { return !panels.loading_recipe (); });
  check (!window ("delete preset?")
         && recipe_settings (store, panel.name, "local") == hidden);
}

void
_operation (desktop &d)
{
  auto &store = d.store ();
  auto &panels = *d.editor ()->panels ();
  auto &editor = d.editor ()->current ()->document.editor;
  check (d.run ("add_exposure"));
  const auto id = editor.current ()->stack.back ().id;
  save_preset (store, "local", { exposure_settings{ 2 }, { "ev" } });
  save_preset (store, "local copy", { exposure_settings{ 2 }, { "ev" } });
  save_color_preset (store, input_color_panel, "local", { narrow });
  check (panels.focus (id));
  check (activate_preset (panels.menu (id), "local"));
  wait ([&] { return !panels.loading_recipe (); });
  _expect (panels.menu (id),
           { "local", "local copy", edit_this, erase, manage }, "local",
           edit_this);
  auto *dialog = _dialog ();
  check (!g_strcmp0 (gtk_editable_get_text (_entry (dialog, "preset name")),
                     "local"));
  click (dialog, "cancel");
  check (panels.reset (id));
  _expect (panels.menu (id), { store_new, "update preset local", manage });
  check (panels.focus (input_colors));
  _choose (panels, input_colors, "local");
  check (panels.reset (input_colors));
  _expect (panels.menu (input_colors),
           { store_new, "update preset local", manage });
  check (panels.focus (id));
  _expect (panels.menu (id), { store_new, manage });
}

void
_write (const std::filesystem::path &path, const pinned_asset &asset)
{
  std::filesystem::create_directories (path.parent_path ());
  std::ofstream out (path, std::ios::binary);
  for (auto byte : asset.bytes ())
    out.put (char (byte));
}

void
_preferences (desktop &d, const profile &paths, const color_panel &panel)
{
  auto &store = d.store ();
  auto &stack = *d.editor ()->panels ();
  check (stack.focus (panel));
  const auto profiles
      = files::discover_profiles (paths.config / "darktable", {});
  const bool input = &panel == &input_colors;
  const auto &entry = (input ? profiles.input : profiles.output).at (0);
  const auto &file = entry.asset;
  auto *field
      = find (GTK_WIDGET (d.window ()),
              [input] (GtkWidget *w)
                {
                  if (!GTK_IS_DROP_DOWN (w))
                    return false;
                  g_autofree char *mismatch
                      = gtk_test_accessible_check_property (
                          GTK_ACCESSIBLE (w), GTK_ACCESSIBLE_PROPERTY_LABEL,
                          input ? "input profile" : "output profile", -1);
                  return !mismatch;
                });
  check (field);
  auto *list = GTK_DROP_DOWN (field);
  auto *model = gtk_drop_down_get_model (list);
  const auto index = [&]
    {
      for (unsigned i = 0; i < g_list_model_get_n_items (model); ++i)
        if (entry.name
            == gtk_string_list_get_string (GTK_STRING_LIST (model), i))
          return i;
      return GTK_INVALID_LIST_POSITION;
    };
  wait ([&] { return index () != GTK_INVALID_LIST_POSITION; });
  gtk_drop_down_set_selected (list, index ());
  const auto expected = d.editor ()->current ()->document.editor.current ();
  check ((input ? expected->color.icc : expected->output_profile)
         == file.id ());
  _choose (stack, panel, store_new);
  auto *create = _dialog ();
  gtk_editable_set_text (_entry (create, "preset name"), "local");
  gtk_check_button_set_active (_option (create, auto_label), true);
  gtk_check_button_set_active (_option (create, filter_label), true);
  auto *pattern = gtk_widget_get_next_sibling (_label (create, "model"));
  check (GTK_IS_ENTRY (pattern));
  gtk_editable_set_text (GTK_EDITABLE (pattern), "other");
  click (create, "save");
  wait ([&] { return !stack.loading_recipe (); });
  _expect (stack.menu (panel), { store_new, manage });
  check (stack.reset (panel));
  save_color_preset (store, panel.name, "amber", {});
  _write (entry.path, builtin_icc (DT_COLORSPACE_SRGB));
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
  auto *row = find (section,
                    [&panel] (GtkWidget *w)
                      {
                        const auto *tip = gtk_widget_get_tooltip_text (w);
                        return GTK_IS_LIST_BOX_ROW (w) && tip
                               && std::string_view (tip).starts_with (
                                   std::string (panel.label) + " - local");
                      });
  check (row);
  gtk_list_box_select_row (GTK_LIST_BOX (gtk_widget_get_parent (row)),
                           GTK_LIST_BOX_ROW (row));
  check (gtk_widget_get_sensitive (button (section, "edit...")));
  click (section, "edit...");
  auto *dialog = _dialog ();
  check (!gtk_widget_get_sensitive (
      GTK_WIDGET (_option (dialog, defaults_label))));
  gtk_check_button_set_active (_option (dialog, filter_label), false);
  gtk_editable_set_text (_entry (dialog, "preset name"), "amber");
  click (dialog, "save");
  click (_dialog ("overwrite preset?"), "no");
  check (window ("edit preset")
         && preset_names (store, panel.name).size () == 2);
  click (dialog, "save");
  click (_dialog ("overwrite preset?"), "yes");
  check (preset_names (store, panel.name)
         == std::vector<std::string>{ "amber" });
  click (preferences, "apply");
  check (std::filesystem::remove (entry.path));
  const auto saved = load_color_preset (store, panel.name, "amber");
  check (saved.profiles.size () == 1
         && saved.profiles.at (file.id ()) == file);
  auto &panels = *d.editor ()->panels ();
  check (panels.focus (panel));
  _choose (panels, panel, "amber");
  const auto &doc = d.editor ()->current ()->document;
  check (doc.resources.assets.at (file.id ()) == file);
  const auto selected = doc.editor.current ();
  check (*selected == *expected);
  _ctrl (d, panel);
  check (doc.editor.current () != selected);
  check (d.run ("undo") && doc.editor.current () == selected);
}
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.profilerecipes", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const std::string_view mode = argc == 2 ? argv[1] : "";
  if (mode == "PREFERENCES")
    {
      _write (paths.config / "darktable/color/in/local.icc",
              builtin_icc (DT_COLORSPACE_DISPLAY_P3));
      _write (paths.config / "darktable/color/out/local.icc",
              builtin_icc (DT_COLORSPACE_ADOBERGB));
    }
  desktop d (app, paths.database);
  const auto path = paths.output / "chart.tif";
  write_chart (path);
  auto source = prepare_import (path);
  source.metadata["model"] = "Alpha";
  if (mode == "FOCUS")
    {
      save_color_preset (d.store (), input_color_panel, "local", { narrow },
                         automatic);
      save_color_preset (d.store (), output_color_panel, "local", { adobe },
                         automatic);
    }
  std::vector photos{ source };
  if (mode == "HELD")
    {
      const auto other = paths.output / "other.tif";
      write_chart (other, 6);
      photos.push_back (prepare_import (other));
    }
  const auto ids = import_photos (d.store (), d.events (), photos);
  const auto id = ids.front ();
  wait ([&] { return !d.busy () && d.browse ().size () == photos.size (); });
  check (d.open (id));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  d.panels ().show ("scopes", false);
  if (mode == "FOCUS")
    _focus (d);
  else if (mode == "OPERATION")
    _operation (d);
  else if (mode == "FAILED")
    _failed_focus (d);
  else
    for (const auto *panel : { &input_colors, &output_colors })
      {
        if (mode == "FILTER")
          _filter (d, *panel);
        else if (mode == "HELD")
          _held_update (d, *panel, ids.back ());
        else if (mode == "STALE")
          _stale (d, *panel);
        else if (mode == "DEFAULTS")
          _defaults (d, *panel);
        else if (mode == "PREFERENCES")
          _preferences (d, paths, *panel);
        else
          _commands (d, *panel);
      }
  const auto final = d.editor ()->current ()->document.editor.current ();
  d.close ();
  wait ([&] { return !d.window (); });
  auto reopened = catalog_store::read_only (paths.database);
  const auto saved = read_document (reopened, id);
  check (*saved.root == *final);
  if (mode == "PREFERENCES")
    for (auto panel : { input_color_panel, output_color_panel })
      {
        const auto value = load_color_preset (reopened, panel, "amber");
        check (value.profiles.size () == 1
               && saved.resources.assets.at (value.profiles.begin ()->first)
                      == value.profiles.begin ()->second);
      }
}
