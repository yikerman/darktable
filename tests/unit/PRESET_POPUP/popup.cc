/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lens/settings.h"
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
#include <sqlite3.h>
#include <thread>
#include <utility>

using namespace dt;
using namespace dt::cases;
using dt::ops::lowlight_settings;

namespace
{
enum class pause_at
{
  none,
  save,
  rows,
  identity
};
std::atomic<pause_at> gate{};
std::atomic<unsigned> arrived{};
const auto main_thread = std::this_thread::get_id ();
std::atomic<unsigned> foreground{}, background{}, lookups{};
std::atomic<bool> hold_commit{}, committing{};
std::atomic<unsigned> rows_closed{};
thread_local bool saving{}, held_rows{};

// stop the editor's actual writer or a menu read before the statement runs
int
_observe (sqlite3 *db, char **, const void *) noexcept
{
  // unlike the COMMIT statement trace, the hook runs with the exclusive lock
  sqlite3_commit_hook (
      db,
      [] (void *) noexcept
        {
          if (std::exchange (saving, false) && hold_commit)
            {
              committing = true;
              hold_commit.wait (true);
              committing = false;
            }
          return 0;
        },
      nullptr);
  return sqlite3_trace_v2 (
      db, SQLITE_TRACE_STMT | SQLITE_TRACE_CLOSE,
      [] (unsigned kind, void *, void *, void *text) noexcept
        {
          if (kind == SQLITE_TRACE_CLOSE)
            {
              if (std::exchange (held_rows, false))
                ++rows_closed;
              return 0;
            }
          std::string_view sql (static_cast<const char *> (text));
          const bool main = std::this_thread::get_id () == main_thread;
          if (sql.starts_with ("SELECT")
              && (sql.contains ("FROM source_metadata")
                  || sql.contains ("FROM styles")))
            ++(main ? foreground : background);
          if (main)
            return 0;
          const bool identity = sql.starts_with ("SELECT id FROM styles");
          if (identity)
            ++lookups;
          if (sql.starts_with ("UPDATE versions SET head="))
            saving = true;
          const auto point = gate.load ();
          const bool commit = sql == "COMMIT" && saving;
          if ((point == pause_at::save && commit)
              || (point == pause_at::rows
                  && sql.starts_with (
                      "SELECT id,name,matching_only FROM styles"))
              || (point == pause_at::identity && identity))
            {
              held_rows = point == pause_at::rows;
              ++arrived;
              gate.wait (point);
              --arrived;
            }
          return 0;
        },
      nullptr);
}

void
_arm (pause_at point)
{
  check (arrived == 0);
  gate = point;
}

void
_release ()
{
  gate = pause_at::none;
  gate.notify_all ();
  wait ([] { return arrived == 0; });
}

void
_responsive (panel_stack &panels)
{
  check (panels.loading_recipe ());
  bool tick = false;
  auto pulse = gtk::after (1, [&] { tick = true; });
  wait ([&] { return tick; }, .3);
  check (panels.loading_recipe ());
}

bool
_has (GtkPopover *menu, const char *label)
{
  return find (GTK_WIDGET (menu),
               [label] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w)
                          && !g_strcmp0 (label,
                                         gtk_label_get_text (GTK_LABEL (w)));
                 });
}

void
_leave (desktop &d, version_id next)
{
  auto *window = GTK_WIDGET (d.window ());
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto photo = room.current ();
  auto &editor = photo->document.editor;
  const ops::lens_settings soft{ .method = ops::lens_method::manual,
                                 .v_strength = .25f };
  auto strong = soft;
  strong.v_strength = .75f;
  save_preset (d.store (), "soft", { soft, { "method", "v_strength" } });
  save_preset (d.store (), "strong", { strong, { "method", "v_strength" } });
  check (room.add_operation (soft));
  const auto id = editor.current ()->stack.back ().id;
  check (panels.focus (id) && room.save ());
  wait ([&] { return !d.busy (); });
  check (panels.focus (input_colors));
  wait ([&] { return !d.busy (); });
  check (preset_to_update (window).name == "soft");

  // one match is running and the next is waiting for the photo's save
  check (photo->actions.send (editor.id (), replace_settings{ id, strong })
         == action_result::changed);
  const auto saved = editor.current ();
  _arm (pause_at::rows);
  check (panels.focus (id));
  wait ([] { return arrived.load (); });
  check (room.save () && room.saving ());
  check (panels.focus (output_colors));
  check (reading_presets (window) && preset_to_update (window).name.empty ());
  check (d.show ("lighttable") && room.leaving ());
  wait ([&] { return !d.editor () && !d.busy (); });
  check (!reading_presets (window)
         && preset_to_update (window).name == "soft");
  check (*read_document (d.store (), photo->document.version ().id).root
         == *saved);

  check (d.open (next));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  const auto other = d.editor ()->current ();
  auto &replacement = *d.editor ()->panels ();
  check (other->document.version ().id == next);
  check (replacement.focus (input_colors));
  wait ([] { return arrived == 2; });
  check (reading_presets (window) && d.busy ()
         && preset_to_update (window).name.empty ());
  const auto target = present (replacement.prepare ("lens"));
  check (replacement.focus (target) && replacement.focused () == target);
  auto &destination = other->document.editor;
  check (!destination.control (target)->enabled);
  auto *menu = replacement.menu (target);
  check (menu);
  _responsive (replacement);
  const auto closed = rows_closed.load ();
  _release ();
  wait ([&] { return rows_closed == closed + 2 && !d.busy (); });
  wait_presets (menu);
  check (_has (menu, "update preset soft")
         && !_has (menu, "update preset strong"));
  check (activate_preset (menu, "soft"));
  wait ([&] { return !d.busy (); });
  check (destination.control (target)->enabled
         && destination.control (target)->params == soft);
}

void
_exercise (desktop &d, version_id next)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto photo = room.current ();
  auto &editor = photo->document.editor;
  check (room.add_operation ("lowlight"));
  const auto id = editor.current ()->stack.back ().id;
  const auto save = [&]
    {
      check (room.save ());
      wait ([&] { return !d.busy () && !photo->document.dirty (); });
    };
  const auto manual = [&] (float value)
    {
      check (
          photo->actions.send (
              editor.id (),
              replace_settings{ id, lowlight_settings{ .blueness = value } })
          == action_result::changed);
    };
  const color_change input{ .working = DT_COLORSPACE_PROPHOTO_RGB };
  const color_change output{ .output = output_color{
                                 { DT_COLORSPACE_DISPLAY_P3, "",
                                   DT_INTENT_PERCEPTUAL, 0, 203 } } };
  const partial_settings studio{ lowlight_settings{ .blueness = 27 },
                                 { "blueness" } };
  save ();
  save_preset (d.store (), "studio", studio);
  save_color_preset (d.store (), input_colors.name, "studio", { input });
  save_color_preset (d.store (), output_colors.name, "studio", { output });
  float value = 1;
  enum class timing
  {
    control,
    opening,
    selecting
  };
  const auto test = [&] (const auto &target, auto matches)
    {
      check (panels.focus (target));
      wait ([&] { return !d.busy (); });
      for (const auto held :
           { timing::control, timing::opening, timing::selecting })
        {
          manual (++value);
          check (panels.focus (target));
          const auto before = editor.current ();
          const auto main = foreground.load ();
          const auto workers = background.load ();
          const auto ids = lookups.load ();
          const auto hold_save = [&]
            {
              _arm (pause_at::save);
              check (room.save ());
              wait ([] { return arrived.load (); });
            };
          if (held == timing::opening)
            hold_save ();
          auto *popup = panels.menu (target);
          check (popup);
          check (gtk_widget_get_mapped (GTK_WIDGET (popup)));
          if (held == timing::opening)
            {
              _responsive (panels);
              check (!gtk_widget_activate_action (GTK_WIDGET (popup),
                                                  "prompt.select", "u", 0u));
              _release ();
            }
          wait_presets (popup);
          check (editor.current () == before && lookups == ids);
          if (held == timing::selecting)
            hold_save ();
          check (activate_preset (popup, "studio"));
          if (held == timing::selecting)
            {
              _responsive (panels);
              check (editor.current () == before);
              _release ();
            }
          wait ([&] { return !d.busy (); });
          check (foreground == main && background > workers);
          check (matches (before));
          check (d.run ("undo") && editor.current () == before);
          save ();
        }
    };
  test (
      id,
      [&] (const auto &)
        {
          return editor.control (id)->params.as<lowlight_settings> ().blueness
                 == 27;
        });
  test (input_colors, [&] (const auto &before)
          { return *editor.current () == with_colors (*before, input); });
  test (output_colors, [&] (const auto &before)
          { return *editor.current () == with_colors (*before, output); });

  check (panels.focus (output_colors));
  const auto initial = editor.current ();
  auto keyboard = gtk::hold (panels.menu (output_colors));
  wait_presets (keyboard.get ());
  send ("windowfocus --sync key Home Return");
  wait (
      [&]
        {
          return !d.busy ()
                 && !gtk_widget_get_parent (GTK_WIDGET (keyboard.get ()));
        });
  check (*editor.current () == with_colors (*initial, output));
  check (d.run ("undo") && editor.current () == initial);
  save ();

  const color_change previous{ .output = output_color{
                                   { DT_COLORSPACE_ADOBERGB, "",
                                     DT_INTENT_PERCEPTUAL, 0, 203 } } };
  save_color_preset (d.store (), output_colors.name, "previous", { previous });
  for (bool reader_first : { true, false })
    {
      check (panels.focus (output_colors));
      check (activate_preset (panels.menu (output_colors), "previous"));
      save ();
      check (last_preset (GTK_WIDGET (d.window ())).name == "previous");
      check (panels.focus (id));
      wait ([&] { return !d.busy (); });
      check (photo->actions.send (editor.id (), set_colors{ output })
             == action_result::changed);
      const auto main = foreground.load ();
      if (reader_first)
        {
          _arm (pause_at::rows);
          check (panels.focus (output_colors));
          wait ([] { return arrived.load (); });
        }
      hold_commit = true;
      check (room.save ());
      wait ([] { return committing.load (); });
      if (reader_first)
        {
          const auto closed = rows_closed.load ();
          _release ();
          wait ([&] { return rows_closed > closed; });
        }
      else
        check (panels.focus (output_colors));
      check (panels.reset (output_colors));
      if (!reader_first)
        {
          check (panels.focus (input_colors));
          check (panels.focus (output_colors));
        }
      auto *menu = panels.menu (output_colors);
      check (menu);
      _responsive (panels);
      hold_commit = false;
      hold_commit.notify_all ();
      wait_presets (menu);
      check (_has (menu, "update preset studio")
             && !_has (menu, "update preset previous"));
      const auto last = last_preset (GTK_WIDGET (d.window ()));
      check (last.operation == output_colors.name && last.name == "studio"
             && foreground == main);
      gtk_popover_popdown (menu);
      save ();
    }

  auto *window = GTK_WIDGET (d.window ());
  focus_preset (window, d.store (), &d.workers (),
                [] (catalog_store &) -> recipe_name
                  { throw catalog_error (SQLITE_BUSY, "busy"); });
  wait ([&] { return !reading_presets (window); });
  auto *uncertain = panels.menu (output_colors);
  wait_presets (uncertain);
  check (_has (uncertain, "studio")
         && !_has (uncertain, "update preset studio"));
  gtk_popover_popdown (uncertain);

  check (panels.focus (id));
  wait ([&] { return !d.busy (); });
  const auto open = [&]
    {
      auto *popup = panels.menu (id);
      check (popup);
      wait_presets (popup);
      return popup;
    };
  const auto before = editor.current ();
  for (bool remove : { false, true })
    {
      auto *popup = open ();
      if (remove)
        check (remove_style (d.store (), "studio", "lowlight"));
      else
        save_preset (d.store (), "studio", studio, {}, {}, "studio");
      check (activate_preset (popup, "studio"));
      wait ([&] { return !d.busy (); });
      check (editor.current () == before);
    }
  save_preset (d.store (), "studio", studio);
  auto *ready = open ();
  _arm (pause_at::identity);
  check (activate_preset (ready, "studio"));
  wait ([] { return arrived.load (); });
  save_preset (d.store (), "renamed", studio, {}, {}, "studio");
  _release ();
  wait ([&] { return !d.busy (); });
  check (editor.current () == before);
  ready = open ();
  auto *button = gtk_widget_get_parent (GTK_WIDGET (ready));
  _arm (pause_at::identity);
  check (activate_preset (ready, "renamed"));
  wait ([] { return arrived.load (); });
  gtk_widget_set_visible (button, false);
  gtk_widget_set_visible (button, true);
  _release ();
  wait ([&] { return !d.busy (); });
  check (editor.current () == before);
  ready = open ();
  check (!activate_preset (ready, "studio")
         && activate_preset (ready, "renamed"));
  wait ([&] { return !d.busy (); });
  check (editor.control (id)->params.as<lowlight_settings> ().blueness == 27);
  check (d.run ("undo") && editor.current () == before);
  save ();

  const auto blocked = [&]
    {
      check (panels.focus (id));
      wait ([&] { return !d.busy (); });
      _arm (pause_at::rows);
      auto popup = gtk::hold (panels.menu (id));
      wait ([] { return arrived.load (); });
      _responsive (panels);
      return popup;
    };
  const auto dismissed = [&] (const auto &menu)
    {
      _release ();
      wait (
          [&]
            {
              return !d.busy ()
                     && !gtk_widget_get_parent (GTK_WIDGET (menu.get ()));
            });
      check (!gtk_widget_get_mapped (GTK_WIDGET (menu.get ())));
    };
  auto escaped = blocked ();
  auto *owner = gtk_widget_get_parent (GTK_WIDGET (escaped.get ()));
  send ("windowfocus --sync key Escape");
  wait ([&] { return !panels.loading_recipe (); });
  dismissed (escaped);
  check (gtk_window_get_focus (d.window ()) == owner);
  auto old = blocked ();
  auto *replacement = panels.menu (id);
  check (replacement && replacement != old.get ());
  dismissed (old);
  wait_presets (replacement);
  check (gtk_widget_get_mapped (GTK_WIDGET (replacement)));
  gtk_popover_popdown (replacement);

  old = blocked ();
  manual (++value);
  check (d.run ("undo") && editor.current () == before);
  dismissed (old);
  check (editor.current () == before);
  save ();
  check (panels.focus (id));
  manual (++value);
  const auto changing = editor.current ();
  _arm (pause_at::save);
  check (room.save ());
  wait ([] { return arrived.load (); });
  old = gtk::hold (panels.menu (id));
  _responsive (panels);
  gtk_popover_popdown (old.get ());
  dismissed (old);
  check (editor.current () == changing);
  old = blocked ();
  check (d.open (next));
  dismissed (old);
  check (room.current ()->document.version ().id == next);
  check (room.panels ()->focus (output_colors));
  wait ([&] { return !d.busy (); });
  _arm (pause_at::rows);
  auto last = gtk::hold (room.panels ()->menu (output_colors));
  wait ([] { return arrived.load (); });
  d.close ();
  _release ();
  wait ([&] { return !d.window (); });
  check (!gtk_widget_get_parent (GTK_WIDGET (last.get ())));
}
}

int
main (int argc, char **argv)
{
  profile paths;
  check (sqlite3_auto_extension (reinterpret_cast<void (*) ()> (_observe))
         == SQLITE_OK);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.presetpopup", G_APPLICATION_NON_UNIQUE);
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
  if (argc == 2 && std::string_view (argv[1]) == "leave")
    {
      _leave (d, ids.back ());
      d.close ();
      wait ([&] { return !d.window (); });
    }
  else
    _exercise (d, ids.back ());
}
