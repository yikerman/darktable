/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lowlight/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/presets.hpp"
#include "ui/panels/color_boundary.hpp"

#include <atomic>
#include <source_location>
#include <sqlite3.h>
#include <thread>
#include <utility>

using namespace dt;
using namespace dt::cases;
using dt::ops::lowlight_settings;

namespace
{
const auto owner = std::this_thread::get_id ();
std::atomic<unsigned> foreground{}, changes{};
std::atomic<bool> hold{}, saving{}, fail_preset{}, fail_save{};
std::atomic<bool> before_begin{}, paused{}, disconnected{};
thread_local bool edit{}, preset{}, watched{};

// stop the editor's own save with its exclusive lock, or force a rollback
int
_observe (sqlite3 *db, char **, const void *) noexcept
{
  sqlite3_commit_hook (
      db,
      [] (void *) noexcept -> int
        {
          if (std::exchange (edit, false) && hold)
            {
              saving = true;
              hold.wait (true);
              saving = false;
              return fail_save.exchange (false);
            }
          if (std::exchange (preset, false))
            {
              ++changes;
              return fail_preset.exchange (false);
            }
          return 0;
        },
      nullptr);
  return sqlite3_trace_v2 (
      db, SQLITE_TRACE_STMT | SQLITE_TRACE_CLOSE,
      [] (unsigned event, void *, void *, void *text) noexcept
        {
          if (event == SQLITE_TRACE_CLOSE)
            {
              if (std::exchange (watched, false))
                disconnected = true;
              return 0;
            }
          const std::string_view sql (static_cast<const char *> (text));
          const bool changing = sql.starts_with ("INSERT INTO styles")
                                || sql.starts_with ("DELETE FROM styles");
          if (std::this_thread::get_id () == owner)
            {
              if (changing || sql.contains ("FROM styles")
                  || sql == "BEGIN IMMEDIATE")
                ++foreground;
            }
          else if (sql == "BEGIN IMMEDIATE" && before_begin.exchange (false))
            {
              watched = true;
              paused = true;
              paused.wait (true);
            }
          else if (changing)
            preset = true;
          else if (sql.starts_with ("UPDATE versions SET head="))
            edit = true;
          else if (sql == "ROLLBACK")
            preset = edit = false;
          return 0;
        },
      nullptr);
}

GtkWidget *
_dialog (const char *title = "edit preset")
{
  wait ([&] { return window (title); });
  return GTK_WIDGET (window (title));
}

GtkEditable *
_field (const char *name)
{
  auto *field = find (
      _dialog (),
      [name] (GtkWidget *w)
        {
          return GTK_IS_ENTRY (w)
                 && !g_strcmp0 (gtk_entry_get_placeholder_text (GTK_ENTRY (w)),
                                name);
        });
  check (field);
  return GTK_EDITABLE (field);
}

bool
_message (GtkWidget *dialog, const char *text)
{
  return find (dialog,
               [text] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w)
                          && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)),
                                         text);
                 });
}

void
_workerless (GtkWidget *root, catalog_store &store,
             const document_session &doc, instance_id id)
{
  const recipe_name key{ "lowlight", "without queue" };
  edit_preset (root, store, doc.editor.current (), id, doc.resources);
  gtk_editable_set_text (_field ("preset name"), key.name.c_str ());
  click (_dialog (), "save");
  check (!window ("edit preset"));
  const auto saved = preset_id (store, key.operation, key.name);
  check (saved.has_value ());
  const auto previous = read_personal_preset (store, key, *saved);
  update_preset (root, store, doc.editor.current (), id, doc.resources,
                 previous, false);
  const auto updated = preset_id (store, key.operation, key.name);
  check (updated && updated->value != saved->value);
  delete_preset (root, store, key, *updated, false);
  check (!preset_id (store, key.operation, key.name));
}

void
_exercise (desktop &d, version_id next)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto photo = room.current ();
  auto &editor = photo->document.editor;
  auto &store = d.store ();
  auto *root = GTK_WIDGET (d.window ());
  check (room.add_operation ("lowlight"));
  const auto id = editor.current ()->stack.back ().id;
  const auto manual = [&] (float value)
    {
      check (
          photo->actions.send (
              editor.id (),
              replace_settings{ id, lowlight_settings{ .blueness = value } })
          == action_result::changed);
    };
  const auto wait_done = [&] { wait ([&] { return !d.busy (); }); };
  const auto save = [&]
    {
      check (room.save ());
      wait_done ();
      check (!photo->document.dirty ());
    };
  const auto choose
      = [&] (const auto &target, const char *label,
             std::source_location at = std::source_location::current ())
    {
      auto *menu = panels.menu (target);
      if (!menu || !activate_preset (menu, label))
        g_error ("missing %s at %u", label, at.line ());
      wait ([&] { return !panels.loading_recipe (); });
    };
  const auto start = [&]
    {
      check (photo->document.dirty ());
      hold = true;
      check (room.save ());
      wait ([] { return saving.load (); });
    };
  const auto release = []
    {
      hold = false;
      hold.notify_all ();
    };
  const auto pause = [&] (GtkWidget *question)
    {
      disconnected = false;
      before_begin = true;
      click (question, "yes");
      wait ([] { return paused.load (); });
    };
  const auto proceed = []
    {
      paused = false;
      paused.notify_all ();
      wait ([] { return disconnected.load (); });
    };
  const auto held = [&] (auto action, bool accepted = true)
    {
      start ();
      const auto main = foreground.load (), count = changes.load ();
      const auto before = editor.current ();
      action ();
      bool tick = false;
      auto pulse = gtk::idle ([&] { tick = true; });
      wait ([&] { return tick; });
      check (saving && foreground == main && changes == count);
      check (panels.loading_recipe () == accepted);
      release ();
      wait_done ();
      check (editor.current () == before && foreground == main);
      check (!posted (d, "database is locked"));
    };
  const auto value = [&] (const char *name)
    {
      return load_preset (store, "lowlight", name)
          .values.as<lowlight_settings> ()
          .blueness;
    };
  const auto current = [&] (const char *name)
    {
      const auto last = last_preset (root);
      check (last.operation == "lowlight" && last.name == name);
    };
  const color_change output{ .output = output_color{
                                 { DT_COLORSPACE_DISPLAY_P3, "",
                                   DT_INTENT_PERCEPTUAL, 0, 203 } } };
  const auto colors = [&] (color_change change)
    {
      check (photo->actions.send (editor.id (), set_colors{ change })
             == action_result::changed);
    };
  const auto original = editor.current ()->output;
  save ();
  _workerless (root, store, photo->document, id);
  save_preset (store, "studio",
               { lowlight_settings{ .blueness = 27 }, { "blueness" } }, {},
               { "blue" });
  save_color_preset (store, output_colors.name, "studio", { output });
  check (panels.focus (id));
  choose (id, "studio");
  save ();
  for (bool accept : { false, true })
    {
      manual (accept ? 11 : 13);
      choose (id, "update preset studio");
      auto *question = _dialog ("update preset?");
      held (
          [&]
            {
              click (question, accept ? "yes" : "no");
              check (!window ("update preset?"));
            },
          accept);
      check (value ("studio") == (accept ? 11 : 27));
      check (recipe_settings (store, "lowlight", "studio").description
             == "blue");
      current ("studio");
    }

  manual (10);
  choose (id, "store new preset...");
  auto *dialog = _dialog ();
  gtk_editable_set_text (_field ("preset name"), "morning");
  gtk_editable_set_text (_field ("description"), "mist");
  gtk_editable_set_text (_field ("priority"), "7");
  auto *title = GTK_WIDGET (_field ("preset name"));
  check (gtk_widget_grab_focus (GTK_WIDGET (_field ("description"))));
  auto *focus = gtk_event_controller_focus_new ();
  gtk_widget_add_controller (title, focus);
  bool left = false;
  auto out = gtk::connect (focus, "leave",
                           [&] { left = gtk_widget_is_sensitive (title); });
  check (gtk_widget_grab_focus (title));
  wait (
      [&]
        {
          return gtk_event_controller_focus_contains_focus (
              GTK_EVENT_CONTROLLER_FOCUS (focus));
        });
  const auto count = changes.load ();
  held (
      [&]
        {
          click (dialog, "save");
          check (left);
          check (!gtk_widget_is_sensitive (button (dialog, "cancel")));
          click (dialog, "save");
          gtk_editable_set_text (_field ("preset name"), "late");
        });
  check (!window ("edit preset") && changes == count + 1);
  check (value ("morning") == 10 && !preset_id (store, "lowlight", "late"));
  check (recipe_settings (store, "lowlight", "morning")
         == recipe_options{ "mist", false, false, 7 });
  current ("morning");

  colors (output);
  choose (id, "edit this preset...");
  dialog = _dialog ();
  gtk_editable_set_text (_field ("preset name"), "studio");
  auto *duplicate
      = find (dialog,
              [] (GtkWidget *w)
                {
                  return GTK_IS_CHECK_BUTTON (w)
                         && !g_strcmp0 (
                             gtk_check_button_get_label (GTK_CHECK_BUTTON (w)),
                             "create duplicate");
                });
  check (duplicate);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (duplicate), true);
  held ([&] { click (dialog, "save"); });
  click (_dialog ("overwrite preset?"), "no");
  check (window ("edit preset") && value ("studio") == 11);
  click (dialog, "save");
  auto *question = _dialog ("overwrite preset?");
  colors ({ .output = output_color{ original } });
  held ([&] { click (question, "yes"); });
  check (!window ("edit preset") && value ("studio") == 10
         && value ("morning") == 10);
  current ("studio");

  choose (id, "studio");
  save ();
  colors (output);
  choose (id, "delete this preset");
  question = _dialog ("delete preset?");
  held ([&] { click (question, "no"); }, false);
  check (value ("studio") == 10);
  colors ({ .output = output_color{ original } });
  choose (id, "delete this preset");
  question = _dialog ("delete preset?");
  held ([&] { click (question, "yes"); });
  check (!preset_id (store, "lowlight", "studio")
         && last_preset (root).name.empty ());
  check (load_color_preset (store, output_colors.name, "studio").colors
         == output);

  choose (id, "edit this preset...");
  dialog = _dialog ();
  colors (output);
  held (
      [&]
        {
          click (dialog, "delete");
          check (gtk_widget_is_sensitive (button (dialog, "cancel")));
          click (dialog, "cancel");
          check (!window ("edit preset"));
        },
      false);
  check (!window ("delete preset?") && value ("morning") == 10);
  choose (id, "edit this preset...");
  dialog = _dialog ();
  manual (12);
  held ([&] { click (dialog, "delete"); });
  click (_dialog ("delete preset?"), "no");
  check (window ("edit preset") && value ("morning") == 10);
  click (dialog, "delete");
  question = _dialog ("delete preset?");
  colors ({ .output = output_color{ original } });
  held ([&] { click (question, "yes"); });
  check (!window ("edit preset") && preset_names (store, "lowlight").empty ());

  constexpr auto hidden = "group|filtered";
  save_preset (
      store, hidden, { lowlight_settings{ .blueness = 14 }, { "blueness" } },
      {}, { .matching_only = true, .conditions = { { "model", "other" } } });
  auto *popup = panels.menu (id);
  auto *anchor = gtk_widget_get_parent (GTK_WIDGET (popup));
  const auto submenu = [&]
    {
      auto *menu = gtk_widget_get_last_child (anchor);
      check (GTK_IS_POPOVER_MENU (menu));
      return GTK_POPOVER (menu);
    };
  d.settings ().set (ask_delete_preset, false);
  check (!activate_preset (popup, hidden)
         && activate_preset (popup, "manage presets...")
         && activate_preset (submenu (), hidden)
         && activate_preset (submenu (), "edit this preset..."));
  dialog = _dialog ();
  check (!g_strcmp0 (gtk_editable_get_text (_field ("preset name")), hidden));
  manual (14);
  held ([&] { click (dialog, "delete"); });
  check (!window ("delete preset?") && !window ("edit preset")
         && !preset_id (store, "lowlight", hidden));

  check (panels.focus (output_colors));
  choose (output_colors, "studio");
  save ();
  check (panels.reset (output_colors));
  const auto unprompted = [&] (const char *command)
    {
      auto *menu = panels.menu (output_colors);
      wait_presets (menu);
      held ([&] { check (activate_preset (menu, command)); });
    };
  unprompted ("update preset studio");
  check (!window ("update preset?"));
  check (load_color_preset (store, output_colors.name, "studio").colors
         == color_change{ .output = output_color{ original } });
  manual (16);
  unprompted ("delete this preset");
  check (!window ("delete preset?")
         && !preset_id (store, output_colors.name, "studio"));
  d.settings ().set (ask_delete_preset, true);
  save ();

  check (panels.focus (id));
  manual (18);
  choose (id, "store new preset...");
  dialog = _dialog ();
  gtk_editable_set_text (_field ("preset name"), "retry");
  check (gtk_widget_grab_focus (GTK_WIDGET (_field ("preset name"))));
  auto *before_failure = gtk_window_get_focus (GTK_WINDOW (dialog));
  fail_preset = true;
  held ([&] { click (dialog, "save"); });
  check (window ("edit preset") && !fail_preset
         && gtk_window_get_focus (GTK_WINDOW (dialog)) == before_failure
         && _message (dialog, "constraint failed")
         && !preset_id (store, "lowlight", "retry"));
  click (dialog, "save");
  wait_done ();
  check (!window ("edit preset") && value ("retry") == 18);
  current ("retry");

  // a new row can appear after opening. the accepted conflict must still
  // refer to exactly the row that was shown
  choose (id, "edit this preset...");
  dialog = _dialog ();
  gtk_editable_set_text (_field ("preset name"), "late");
  const partial_settings replacement{ lowlight_settings{ .blueness = 30 },
                                      { "blueness" } };
  save_preset (store, "late", replacement);
  click (dialog, "save");
  question = _dialog ("overwrite preset?");
  pause (question);
  save_preset (store, "late",
               { lowlight_settings{ .blueness = 39 }, { "blueness" } }, {}, {},
               "late");
  proceed ();
  wait_done ();
  check (window ("edit preset") && _message (dialog, "preset has changed"));
  check (value ("retry") == 18 && value ("late") == 39);
  click (dialog, "cancel");

  manual (19);
  save ();
  choose (id, "update preset retry");
  pause (_dialog ("update preset?"));
  save_preset (store, "retry", replacement, {}, {}, "retry");
  proceed ();
  wait_done ();
  wait ([&] { return posted (d, "preset has changed"); });
  check (value ("retry") == 30);

  // the worker can also be admitted first. its busy reply must park the
  // captured value until the editor acknowledges this save
  manual (20);
  save ();
  choose (id, "update preset retry");
  pause (_dialog ("update preset?"));
  colors (output);
  start ();
  proceed ();
  check (panels.loading_recipe ());
  // the retry can in turn cross the next automatic save
  disconnected = false;
  before_begin = true;
  release ();
  wait ([] { return paused.load (); });
  check (!room.saving ());
  colors ({ .output = output_color{ original } });
  start ();
  proceed ();
  check (panels.loading_recipe ());
  auto *again = panels.menu (id);
  check (again);
  release ();
  wait_presets (again);
  check (activate_preset (again, "edit this preset..."));
  dialog = _dialog ();
  check (
      value ("retry") == 20
      && !g_strcmp0 (gtk_editable_get_text (_field ("preset name")), "retry"));
  click (dialog, "cancel");

  // an independent activation after acceptance is the newer choice
  manual (24);
  save ();
  choose (id, "update preset retry");
  pause (_dialog ("update preset?"));
  check (panels.preset (id, "late"));
  proceed ();
  wait_done ();
  check (value ("retry") == 24
         && editor.control (id)->params.as<lowlight_settings> ().blueness
                == 39);
  current ("late");
  choose (id, "retry");
  save ();

  manual (21);
  choose (id, "update preset retry");
  question = _dialog ("update preset?");
  fail_save = true;
  held ([&] { click (question, "yes"); });
  check (!fail_save && value ("retry") == 21);
  save ();

  // unbinding the panel must revoke its reply but preserve the accepted
  // update, even when the SQLite busy result arrives after unbinding
  manual (22);
  save ();
  choose (id, "update preset retry");
  pause (_dialog ("update preset?"));
  colors (output);
  start ();
  check (d.open (next));
  remember_preset (root, { "lowlight", "late" });
  proceed ();
  release ();
  wait_done ();
  check (room.current ()->document.version ().id == next);
  check (!posted (d, "database is locked") && value ("retry") == 22);
  current ("late");

  check (room.add_operation ("lowlight"));
  const auto second = room.current ();
  const auto second_id = second->document.editor.current ()->stack.back ().id;
  auto &other = *room.panels ();
  check (other.focus (second_id));
  check (activate_preset (other.menu (second_id), "store new preset..."));
  dialog = _dialog ();
  gtk_editable_set_text (_field ("preset name"), "closing");
  const auto closing
      = second->document.editor.control (second_id)->params.get ("blueness");
  hold = true;
  check (room.save ());
  wait ([] { return saving.load (); });
  click (dialog, "save");
  bool drained = false;
  d.leave ([&] { drained = true; });
  disconnected = false;
  before_begin = true;
  release ();
  wait ([] { return paused.load (); });
  check (room.leaving () && !room.saving ());
  // asking for a menu must not take away the leave continuation
  auto late = gtk::hold (other.menu (second_id));
  check (late && gtk_widget_get_mapped (GTK_WIDGET (late.get ())));
  proceed ();
  wait ([&] { return drained; });
  check (!d.window () && !window ("edit preset")
         && value ("closing") == closing);
}
}

int
main ()
{
  profile paths;
  check (sqlite3_auto_extension (reinterpret_cast<void (*) ()> (_observe))
         == SQLITE_OK);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.presetcommit", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  const auto file = paths.output / "first.tif",
             other = paths.output / "second.tif";
  write_chart (file);
  write_chart (other, 6);
  const auto ids = import_photos (
      d.store (), d.events (),
      std::array{ prepare_import (file), prepare_import (other) });
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  check (d.open (ids.front ()));
  wait ([&] { return !d.busy () && d.editor ()->current (); });
  d.panels ().show ("scopes", false);
  _exercise (d, ids.back ());
  desktop replacement (app, paths.output / "replacement.db");
  wait ([&] { return !replacement.busy (); });
  check (last_preset (GTK_WIDGET (replacement.window ())).name.empty ());
  check (preset_names (replacement.store (), "lowlight").empty ());
  replacement.close ();
  wait ([&] { return !replacement.window (); });
}
