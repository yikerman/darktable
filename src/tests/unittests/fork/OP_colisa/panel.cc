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
  const instance_id id{7};
  if(actions.send(session, add_instance{{id, defaults("colisa")}}) != action_result::changed) return 1;
  const auto initial = editor.current();
  const auto values = [&]() -> const operation_values & {
    return std::get<operation_values>(editor.current()->stack.front().params);
  };
  auto *window = GTK_WINDOW(gtk_window_new());
  auto *host = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child(window, GTK_WIDGET(host));
  GtkWidget *saturation;
  {
    panel_stack panels(host, store, image, events, {}, 0, editor_panels(), {});
    gtk_window_present(window);
    if(!panels.focus(id)) return 2;
    auto *contrast = panels.control(id);
    auto *brightness = gtk_widget_get_next_sibling(contrast);
    saturation = gtk_widget_get_next_sibling(brightness);
    for(auto *slider : {contrast, brightness, saturation})
    {
      auto *entry = bauhaus::entry(slider);
      double low, high;
      gtk_spin_button_get_range(entry, &low, &high);
      if(low != -1 || high != 1 || gtk_spin_button_get_value(entry) != 0
         || gtk_spin_button_get_digits(entry) != 2 || !gtk_widget_grab_focus(GTK_WIDGET(entry))) return 3;
      gtk_test_accessible_assert_role(gtk_widget_get_last_child(slider), GTK_ACCESSIBLE_ROLE_SLIDER);
    }
    gtk_spin_button_set_value(bauhaus::entry(contrast), -.5);
    gtk_spin_button_set_value(bauhaus::entry(brightness), .25);
    gtk_spin_button_set_value(bauhaus::entry(saturation), .75);
    const auto adjusted = editor.current();
    if(values().get("contrast") != -.5f || values().get("brightness") != .25f
       || values().get("saturation") != .75f) return 4;
    auto *reset = gtk_widget_get_last_child(gtk_widget_get_first_child(saturation));
    g_signal_emit_by_name(reset, "clicked");
    if(values().get("contrast") != -.5f || values().get("brightness") != .25f
       || values().get("saturation") != 0 || editor.dragging()) return 5;
    if(actions.send(session, undo{}) != action_result::changed || editor.current() != adjusted
       || gtk_spin_button_get_value(bauhaus::entry(saturation)) != .75) return 6;
    const operation_shortcut key{GDK_KEY_s, GDK_ALT_MASK, id, "colisa", "saturation", -75};
    if(!activate_shortcut({&key, 1}, key.key, key.modifiers, editor, actions)
       || values().get("saturation") != 0 || !panels.reset(id) || *editor.current() != *initial) return 7;
    actions.send(session, undo{});
    actions.send(session, undo{});
    if(editor.current() != adjusted) return 8;
    g_object_ref(saturation);
  }
  gtk_window_destroy(window);
  const auto saved = editor.current();
  gtk_spin_button_set_value(bauhaus::entry(saturation), -1);
  g_object_unref(saturation);
  if(editor.current() != saved || !image->document.save(store, events)) return 9;
  const auto reopened = document_session::open(store, version);
  if(*reopened.editor.current() != *saved) return 10;
}
