/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "libs/modulegroups.hpp"
#include "tests/unittests/fork/support/profile.h"

#include <array>
#include <fstream>

using namespace dt;

int main()
{
  cases::profile paths;
  gtk_init();
  catalog_store store(paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream(path) << "photo";
  const auto version = import_source(store, events, path);
  auto image = std::make_shared<bound_image>(store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{9};
  const auto session = editor.id();
  if(actions.send(session, add_instance{{id, defaults("vibrance")}}) != action_result::changed) return 1;
  const auto initial = editor.current();
  auto *host = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
  g_object_ref_sink(host);
  GtkWidget *stale;
  {
    panel_stack panels(host, store, image, events, {}, 0, editor_panels(), {});
    stale = panels.control(id);
    if(!stale || gtk_spin_button_get_value(bauhaus::entry(stale)) != 25
       || gtk_spin_button_get_digits(bauhaus::entry(stale)) != 2) return 2;
    g_object_ref(stale);
    gtk_spin_button_set_value(bauhaus::entry(stale), 35);
  }
  const auto direct = editor.current();
  gtk_spin_button_set_value(bauhaus::entry(stale), 19);
  g_object_unref(stale);
  if(editor.current() != direct || editor.dragging()
     || actions.send(session, undo{}) != action_result::changed || editor.current() != initial) return 3;

  std::array keys{operation_shortcut{GDK_KEY_v, GDK_ALT_MASK, id, "vibrance", "amount", 10},
                  operation_shortcut{GDK_KEY_a, GDK_ALT_MASK, id, "vibrance", "unknown", 1},
                  operation_shortcut{GDK_KEY_b, GDK_ALT_MASK, id, "velvia", "amount", 1}};
  const auto shortcut = [&](guint key) { return activate_shortcut(keys, key, GDK_ALT_MASK, editor, actions); };
  if(shortcut(GDK_KEY_a) || shortcut(GDK_KEY_b) || !shortcut(GDK_KEY_v)
     || *editor.current() != *direct) return 4;
  {
    panel_stack panels(host, store, image, events, {}, 0, editor_panels(), {});
    auto *slider = panels.control(id);
    if(!slider || g_strcmp0(gtk_widget_get_tooltip_text(slider), "the amount of vibrance")) return 5;
    auto *entry = bauhaus::entry(slider);
    if(gtk_spin_button_get_value(entry) != 35 || actions.send(session, undo{}) != action_result::changed
       || editor.current() != initial || gtk_spin_button_get_value(entry) != 25) return 6;
    keys[0].steps = 100;
    if(!shortcut(GDK_KEY_v) || gtk_spin_button_get_value(entry) != 100 || !panels.reset(id)
       || *editor.current() != *initial || gtk_spin_button_get_value(entry) != 25) return 7;
    gtk_spin_button_set_value(entry, 37.25);
  }
  g_object_unref(host);
  if(!image->document.save(store, events)) return 8;
  const auto reopened = document_session::open(store, version);
  if(*reopened.editor.current() != *editor.current()
     || std::get<operation_values>(reopened.editor.current()->stack[0].params).get("amount") != 37.25f) return 9;
}
