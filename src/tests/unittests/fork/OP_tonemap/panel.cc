/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "libs/modulegroups.hpp"
#include "tests/unittests/fork/support/profile.h"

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
  const auto session = editor.id();
  const instance_id id{8};
  if(actions.send(session, add_instance{{id, defaults("tonemap")}}) != action_result::changed) return 1;
  const auto initial = editor.current();
  auto *window = GTK_WINDOW(gtk_window_new());
  auto *host = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child(window, GTK_WIDGET(host));
  GtkSpinButton *stale;
  {
    panel_stack panels(host, store, image, events, {}, 0, editor_panels(), {});
    auto *contrast = panels.control(id);
    auto *extent = gtk_widget_get_next_sibling(contrast);
    if(!extent || gtk_spin_button_get_value(bauhaus::entry(contrast)) != 2.5
       || gtk_spin_button_get_value(bauhaus::entry(extent)) != 30) return 2;
    gtk_window_present(window);
    auto *track = bauhaus::track(extent);
    gtk_test_widget_wait_for_draw(track);
    if(!gtk_widget_grab_focus(track)) return 3;
    const char *label = "spatial extent (%)"; // GTK makes a format of a literal
    gtk_test_accessible_assert_property(GTK_ACCESSIBLE(track), GTK_ACCESSIBLE_PROPERTY_LABEL, label);
    const operation_preset custom{"soft", {{"contrast", 1.75f}, {"extent", 50.f}}};
    if(actions.send(session, replace_settings{id, preset("tonemap", custom)}) != action_result::changed
       || gtk_spin_button_get_value(bauhaus::entry(contrast)) != 1.75
       || gtk_spin_button_get_value(bauhaus::entry(extent)) != 50) return 4;
    const auto applied = editor.current();
    stale = bauhaus::entry(extent);
    g_object_ref(stale);
    gtk_spin_button_set_value(stale, 12.75);
    const auto edited = editor.current();
    const auto &fields = std::get<operation_values>(edited->stack.front().params);
    if(fields.get("extent") != 12.75f || fields.get("contrast") != 1.75f || editor.dragging()) return 5;
    if(actions.send(session, undo{}) != action_result::changed || editor.current() != applied
       || gtk_spin_button_get_value(stale) != 50) return 6;
    if(actions.send(session, redo{}) != action_result::changed || editor.current() != edited
       || !panels.reset(id) || *editor.current() != *initial) return 7;
    if(actions.send(session, undo{}) != action_result::changed || editor.current() != edited) return 8;
  }
  const auto saved = editor.current();
  gtk_spin_button_set_value(stale, 99);
  g_object_unref(stale);
  gtk_window_destroy(window);
  if(editor.current() != saved || !image->document.save(store, events)) return 9;
  const auto reopened = document_session::open(store, version);
  if(*reopened.editor.current() != *saved) return 10;
}
