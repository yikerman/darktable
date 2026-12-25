/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/session_store.h"
#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"
#include <fstream>

using namespace dt;

int
main ()
{
  gtk_init ();
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto id = import_source (store, events, path);
  auto doc = document_session::open (store, id);
  edit_actions actions (doc.editor, events);
  const auto session = doc.editor.id ();
  const instance_id op{ 1 };
  actions.send (session, add_instance{ { op, defaults ("velvia") } });
  auto fields = field_panel ({ doc.editor, actions, events, {} }, op);
  g_object_ref_sink (fields.widget);
  auto *strength = fields.primary;
  auto *bias = gtk_widget_get_next_sibling (strength);
  gtk_spin_button_set_value (bauhaus::entry (strength), 60);
  gtk_spin_button_spin (bauhaus::entry (bias), GTK_SPIN_STEP_BACKWARD, .01);
  auto *reset
      = gtk_widget_get_last_child (gtk_widget_get_first_child (strength));
  g_signal_emit_by_name (reset, "clicked");
  const auto root = doc.editor.current ();
  const auto &values = std::get<operation_values> (root->stack[0].params);
  if (values.get ("strength") != 25 || values.get ("bias") != .99f
      || gtk_spin_button_get_digits (bauhaus::entry (bias)) != 2)
    return 1;
  actions.send (session, undo{});
  if (std::get<operation_values> (doc.editor.current ()->stack[0].params)
          .get ("strength")
      != 60)
    return 2;
  actions.send (session, redo{});
  fields.unbind ();
  gtk_spin_button_set_value (bauhaus::entry (bias), 0);
  g_object_unref (fields.widget);
  if (!doc.save (store, events))
    return 3;
  const auto reopened = document_session::open (store, id);
  if (*reopened.editor.current () != *root)
    return 4;
}
