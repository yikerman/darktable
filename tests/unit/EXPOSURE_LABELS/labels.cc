/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_heading (darkroom &room, instance_id id)
{
  auto *heading
      = find (room.page (panel_page::modules),
              [id] (GtkWidget *w)
                {
                  const auto *address = gtk::attached<field_address> (w);
                  return GTK_IS_TOGGLE_BUTTON (w) && address
                         && address->id == id && address->key.empty ();
                });
  check (heading && gtk_widget_get_mapped (heading));
  return heading;
}

static void
_instance_action (darkroom &room, instance_id id, const char *action)
{
  auto *header = gtk_widget_get_parent (_heading (room, id));
  auto *multi = find (header,
                      [] (GtkWidget *w)
                        {
                          const auto *text = gtk_widget_get_tooltip_text (w);
                          return text
                                 && std::string_view (text).starts_with (
                                     "multiple instance actions");
                        });
  check (multi);
  g_signal_emit_by_name (multi, "clicked");
  auto *menu
      = find (multi, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (menu && activate_preset (GTK_POPOVER (menu), action));
}

static void
_step (GtkWidget *slider)
{
  auto *track = bauhaus::track (slider);
  check (gtk_widget_get_mapped (track) && gtk_widget_grab_focus (track));
  send ("windowfocus --sync key Right");
}

int
main ()
{
  const profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.exposurelabels", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  const auto file = paths.output / "labels.dng";
  const auto other_file = paths.output / "other.dng";
  write_sensor (file, { input_kind::bayer });
  write_sensor (other_file, { input_kind::bayer },
                [] (int, int) { return .25f; });
  const auto versions = import_photos (
      d.store (), d.events (),
      std::array{ prepare_import (file), prepare_import (other_file) });
  check (versions.size () == 2);
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  const auto open = [&] (version_id id)
    {
      check (d.open (id));
      wait (
          [&]
            {
              return d.editor () && d.editor ()->current () && !d.busy ()
                     && d.editor ()->current ()->document.version ().id == id;
            },
          15);
    };
  open (versions.front ());
  const auto room = [&] () -> darkroom & { return *d.editor (); };
  const auto panels = [&] () -> panel_stack & { return *room ().panels (); };
  const auto editor = [&] () -> edit_session &
    { return room ().current ()->document.editor; };
  const auto item
      = [&] (instance_id id) { return present (editor ().control (id)); };
  const auto id = present (panels ().prepare ("exposure"));
  check (panels ().focus (id));
  int mismatches = 0;
  const auto label
      = [&] (instance_id target, const char *key, const char *expected,
             std::source_location at = std::source_location::current ())
    {
      auto *w = panels ().field (target, key);
      check (w && gtk_widget_get_mapped (w), at);
      auto *title
          = find (w, [] (GtkWidget *child) { return GTK_IS_LABEL (child); });
      check (title && gtk_widget_get_mapped (title), at);
      const auto *text = gtk_label_get_text (GTK_LABEL (title));
      g_autofree char *track = gtk_test_accessible_check_property (
          GTK_ACCESSIBLE (bauhaus::track (w)), GTK_ACCESSIBLE_PROPERTY_LABEL,
          expected);
      g_autofree char *entry = gtk_test_accessible_check_property (
          GTK_ACCESSIBLE (bauhaus::entry (w)), GTK_ACCESSIBLE_PROPERTY_LABEL,
          expected);
      if (g_strcmp0 (text, expected) || track || entry)
        {
          ++mismatches;
          g_printerr (
              "%u: %s %s expected [%s], got [%s]; track [%s], entry [%s]\n",
              at.line (), panels ().groups ().quick () ? "quick" : "full", key,
              expected, text, track ? track : expected,
              entry ? entry : expected);
        }
    };
  const auto caption = [&] (instance_id target, const char *name)
    {
      check (item (target).name == name);
      const auto full = std::format ("exposure - {}", name);
      auto *heading = _heading (room (), target);
      const auto visible = std::format ("\u2022 {}", name);
      check (find (heading,
                   [&] (GtkWidget *w)
                     {
                       return GTK_IS_LABEL (w) && gtk_widget_get_mapped (w)
                              && gtk_label_get_text (GTK_LABEL (w)) == visible;
                     }));
      gtk_test_accessible_assert_property (
          heading, GTK_ACCESSIBLE_PROPERTY_LABEL, full.c_str ());
    };
  caption (id, "scene-referred default");
  label (id, "ev", "exposure");
  label (id, "black", "black level correction");
  auto *menu = panels ().menu (id);
  check (menu && activate_preset (menu, "magic lantern defaults"));
  wait (
      [&]
        {
          return item (id).params.as<exposure_settings> ().deflicker
                 && !panels ().loading_recipe ();
        });
  caption (id, "magic lantern defaults");
  label (id, "percentile", "percentile");
  label (id, "target", "target level");
  label (id, "black", "black level correction");
  check (d.run ("undo"));
  caption (id, "scene-referred default");
  label (id, "ev", "exposure");
  check (d.run ("redo"));
  caption (id, "magic lantern defaults");
  label (id, "percentile", "percentile");

  const auto rename = [&] (instance_id target, const char *name)
    {
      _instance_action (room (), target, "rename");
      auto *entry = find (room ().page (panel_page::modules),
                          [] (GtkWidget *w)
                            {
                              return gtk_widget_get_mapped (w)
                                     && !g_strcmp0 (gtk_widget_get_name (w),
                                                    "instance-name");
                            });
      check (entry);
      gtk_editable_set_text (GTK_EDITABLE (entry), name);
      g_signal_emit_by_name (entry, "activate");
    };
  rename (id, "meter left");
  caption (id, "meter left");
  label (id, "target", "target level");
  check (panels ().reset (id));
  caption (id, "meter left");
  label (id, "ev", "exposure");

  panels ().show (panel_page::quick);
  check (panels ().groups ().quick ());
  caption (id, "meter left");
  label (id, "ev", "exposure");
  rename (id, "meter right");
  caption (id, "meter right");
  label (id, "ev", "exposure");
  check (d.run ("undo"));
  caption (id, "meter left");
  label (id, "ev", "exposure");

  check (panels ().focus (id));
  _instance_action (room (), id, "duplicate instance");
  const auto duplicated = editor ().current ();
  const auto duplicate = std::ranges::find_if (
      duplicated->stack, [id] (const instance &i)
        { return i.id != id && i.params.is<exposure_settings> (); });
  check (duplicate != duplicated->stack.end ()
         && duplicate->params == item (id).params);
  const auto copy = duplicate->id;
  check (panels ().focus (copy));
  label (copy, "ev", "exposure");
  _step (panels ().field (copy, "ev"));
  wait (
      [&]
        {
          return editor ().current () != duplicated && !editor ().dragging ();
        });
  check (item (copy).params.as<exposure_settings> ().ev
         > duplicate->params.as<exposure_settings> ().ev);
  check (item (id) == *find_instance (*duplicated, id));
  check (d.run ("undo") && editor ().current () == duplicated);

  panels ().show (panel_page::quick);
  caption (copy, "1");
  label (copy, "ev", "exposure");
  const auto before = editor ().current ();
  _step (panels ().field (copy, "ev"));
  wait (
      [&]
        { return editor ().current () != before && !editor ().dragging (); });
  check (item (copy).params.as<exposure_settings> ().ev
         > find_instance (*before, copy)->params.as<exposure_settings> ().ev);
  check (item (id) == *find_instance (*before, id));
  const auto stepped = editor ().current ();
  check (d.run ("undo") && editor ().current () == before);
  label (copy, "ev", "exposure");
  check (d.run ("redo") && editor ().current () == stepped);
  label (copy, "ev", "exposure");

  check (panels ().focus (id) && gtk_widget_grab_focus (room ().canvas ()));
  const shortcut_target target{ "ev", "exposure", shortcut_effect::up, 1 };
  check (shortcuts::resolve (d, target) == id);
  shortcuts::store (d, { { { inputs::kind::key, GDK_KEY_F8 }, target } });
  send ("windowfocus --sync key F8");
  wait (
      [&]
        {
          return shortcut_feedback (
              d, "exposure \u2022 meter left / exposure : ");
        });
  check (item (id).params.as<exposure_settings> ().ev
         > find_instance (*stepped, id)->params.as<exposure_settings> ().ev);
  check (item (copy) == *find_instance (*stepped, copy));
  const auto saved = editor ().accepted ();
  open (versions.back ());
  open (versions.front ());
  check (*editor ().current () == *saved);
  check (panels ().focus (id));
  caption (id, "meter left");
  label (id, "ev", "exposure");
  panels ().show (panel_page::quick);
  caption (copy, "1");
  label (copy, "ev", "exposure");
  d.close ();
  wait ([&] { return !d.window (); }, 15);
  return mismatches != 0;
}
