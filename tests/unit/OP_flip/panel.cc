/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/module_header.hpp"

using namespace dt;
using namespace dt::cases;

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.orientation", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto file = paths.output / "test.tif";
  write_chart (file);
  catalog_store store (paths.database);
  edit_events events;
  const auto id = import_source (store, events, file);
  desktop d (app, paths.database);
  wait ([&] { return !d.busy (); });
  check (d.open (id));
  wait ([&] { return d.editor ()->current () && !d.busy (); });
  auto image = d.editor ()->current ();
  auto &editor = image->document.editor;
  const auto before = editor.current ();
  const auto n = editor.revisions ().size ();
  send ("windowfocus --sync key bracketright");
  wait ([&] { return editor.current () != before && !d.busy (); });
  const auto turned = editor.current ();
  check (editor.revisions ().size () == n + 1);
  const auto item = std::ranges::find_if (
      turned->stack,
      [] (const instance &i) { return i.params.is<ops::flip_settings> (); });
  check (item != turned->stack.end ()
         && item->params.as<ops::flip_settings> ().value
                == ops::orientation::right);
  const auto target = item->id;
  check (item->name == "rotate by -90 degrees" && !item->name_edited);
  check (d.run ("undo"));
  check (editor.current () == before);
  check (d.run ("redo"));
  check (d.editor ()->panels ()->focus (target));
  wait ([&] { return d.editor ()->panels ()->control (target) != nullptr; });
  auto *ccw = d.editor ()->panels ()->control (target);
  auto *cw = gtk_widget_get_next_sibling (ccw);
  g_signal_emit_by_name (ccw, "clicked");
  check (editor.revisions ().size () == n + 2);
  const auto upright = editor.current ();
  check (
      find_instance (*upright, target)->params.as<ops::flip_settings> ().value
      == ops::orientation::upright);
  check (editor.control (target)->name == "no rotation");
  g_signal_emit_by_name (cw, "clicked");
  check (*editor.current () == *turned);
  send ("key bracketleft");
  wait ([&] { return *editor.current () == *upright && !d.busy (); });
  const auto from_key = editor.current ();
  auto &panels = *d.editor ()->panels ();
  check (panels.reset (target));
  check (editor.control (target)->name == "auto");
  check (d.run ("undo") && editor.current () == from_key);
  save_preset (
      store, "mirror",
      { ops::flip_settings{ ops::orientation::vertical }, { "orientation" } },
      {});
  check (panels.preset (target, "mirror"));
  check (editor.control (target)->name == "mirror");
  const auto named = editor.current ();
  d.change_settings ([] (settings_store &prefs)
                       { prefs.set (automatic_name, false); });
  check (editor.current () == named);
  check (panels.reset (target) && editor.control (target)->name.empty ());
  check (d.run ("undo") && editor.current () == named);
  check (d.run ("flip/vertical") && editor.control (target)->name.empty ());
  check (d.run ("undo") && editor.current () == named);
  check (d.run ("undo") && editor.current () == from_key);
  check (panels.preset (target, "mirror")
         && editor.control (target)->name.empty ());
  d.change_settings ([] (settings_store &prefs)
                       { prefs.set (automatic_name, true); });
  auto manual
      = checked (rename_instance (*editor.current (), target, "my camera"));
  check (image->actions.send (editor.id (),
                              apply_revision{ editor.current (), manual })
         == action_result::changed);
  check (panels.reset (target));
  check (d.run ("flip/right"));
  check (panels.preset (target, "mirror"));
  check (editor.control (target)->name == "my camera"
         && editor.control (target)->name_edited);
  const auto final = editor.current ();
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor () && !d.busy (); });
  check (*document_session::open (store, id).editor.current () == *final);
  gtk_window_close (d.window ());
}
