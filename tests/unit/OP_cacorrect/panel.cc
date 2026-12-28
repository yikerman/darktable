/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrect/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/OP_crop/labels.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/views/darkroom.hpp"

using namespace dt;
using dt::ops::cacorrect_settings;
using passes = cacorrect_settings::passes;
using dt::cases::check;

static bool
_warning (GtkWidget *w)
{
  if (GTK_IS_LABEL (w)
      && std::string_view (gtk_label_get_text (GTK_LABEL (w)))
             == "automatic chromatic aberration correction\nonly for Bayer "
                "raw files with 3 color channels")
    return true;
  for (auto *child = gtk_widget_get_first_child (w); child;
       child = gtk_widget_get_next_sibling (child))
    if (_warning (child))
      return true;
  return false;
}

int
main ()
{
  cases::profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.cacorrect", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers{ 2 };
  const auto bayer = paths.home / "bayer.dng", other = paths.home / "fuji.dng";
  cases::write_mosaic (bayer, false);
  cases::write_mosaic (other, true);
  const auto photos = import_photos (
      store, events,
      std::array{ prepare_import (bayer), prepare_import (other) });
  darkroom room (app, store, events, workers);
  const auto wait = [&]
    {
      while (room.busy ())
        g_main_context_iteration (nullptr, true);
      check (room.error ().empty ());
    };
  const auto entry = [&]
    {
      const auto snapshot = room.current ()->document.editor.current ();
      auto found = std::ranges::find_if (
          snapshot->stack, [] (const instance &i)
            { return i.params.is<cacorrect_settings> (); });
      check (found != snapshot->stack.end ());
      return *found;
    };
  const auto values
      = [&] { return entry ().params.as<cacorrect_settings> (); };
  const auto field = [&] (const char *key)
    { return room.panels ()->field (entry ().id, key); };
  const auto warning = [&] { return _warning (room.scopes ()); };
  check (room.open (photos[0]));
  wait ();
  check (room.add_operation ("cacorrect"));
  wait ();
  const auto id = entry ().id;
  auto *choice = GTK_DROP_DOWN (field ("iterations"));
  auto *button = GTK_CHECK_BUTTON (field ("avoidshift"));
  check (choice && button && !warning () && room.panels ()->focus (id));
  check (gtk_drop_down_get_selected (choice) == 1
         && !gtk_check_button_get_active (button));
  for (unsigned i : { 0u, 2u, 3u, 1u, 4u })
    {
      gtk_drop_down_set_selected (choice, i);
      wait ();
      check (values ().iterations == passes (i));
    }
  gtk_check_button_set_active (button, true);
  wait ();
  check (values ().avoidshift);
  const cacorrect_settings saved{ passes::three, true };
  save_preset (store, "check", { saved, { "iterations", "avoidshift" } });
  check (room.panels ()->preset (id, "check"));
  wait ();
  check (values () == saved && gtk_drop_down_get_selected (choice) == 2);
  check (room.panels ()->reset (id));
  wait ();
  check (values () == cacorrect_settings{}
         && gtk_drop_down_get_selected (choice) == 1
         && !gtk_check_button_get_active (button));
  room.history (false);
  wait ();
  check (values () == saved && gtk_check_button_get_active (button)
         && room.save ());
  auto old_choice = gtk::hold (choice);
  auto old_button = gtk::hold (button);
  check (room.open (photos[1]));
  wait ();
  const auto before = room.current ()->document.editor.current ();
  check (!room.add_operation ("cacorrect")
         && room.current ()->document.editor.current () == before);
  check (room.error () == "operation unavailable at this stage");
  check (room.open (photos[1]));
  wait ();
  const auto image = room.current ();
  auto &editor = image->document.editor;
  // an existing revision can still carry the unsupported correction
  check (image->actions.send (editor.id (),
                              add_default{ { editor.next_instance ().value (),
                                             cacorrect_settings{} } })
         == action_result::changed);
  wait ();
  check (room.current ()->document.editor.current ()->input.kind
         == input_kind::xtrans);
  check (!field ("iterations") && !field ("avoidshift"));
  check (warning ());
  check (room.panels ()->preset (entry ().id, "check"));
  wait ();
  check (warning () && values () == saved);
  check (room.open (photos[0]));
  wait ();
  gtk_drop_down_set_selected (old_choice.get (), 0);
  gtk_check_button_set_active (old_button.get (), false);
  check (values () == saved && !warning ());
  check (gtk_drop_down_get_selected (GTK_DROP_DOWN (field ("iterations"))) == 2
         && gtk_check_button_get_active (
             GTK_CHECK_BUTTON (field ("avoidshift"))));
}
