/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

#include <array>
#include <fstream>

using namespace dt;

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const instance_id id{ 1 };
  actions.send (editor.id (), add_instance{ { id, defaults ("censorize") } });
  auto panel = field_panel ({ editor, actions, events, {} }, id);
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, panel.widget);
  gtk_window_present (window);

  const auto read = [&] { return editor.current ()->stack.front ().params; };
  const std::array keys{ "radius_1", "pixelate", "radius_2", "noise" };
  const std::array labels{ "input blur radius", "pixelization radius",
                           "output blur radius", "noise level" };
  std::array<GtkWidget *, 4> controls{};
  auto *widget = panel.primary;
  for (std::size_t i = 0; i < controls.size (); ++i)
    {
      controls[i] = widget;
      auto *track = bauhaus::track (widget);
      gtk_test_accessible_assert_role (GTK_ACCESSIBLE (track),
                                       GTK_ACCESSIBLE_ROLE_SLIDER);
      gtk_test_accessible_assert_property (
          GTK_ACCESSIBLE (track), GTK_ACCESSIBLE_PROPERTY_LABEL, labels[i]);
      if (gtk_spin_button_get_value (bauhaus::entry (widget)) != 0)
        return 1;
      widget = gtk_widget_get_next_sibling (widget);
    }

  const auto set = [&] (int i, double value)
    { gtk_spin_button_set_value (bauhaus::entry (controls[i]), value); };
  set (0, 33.5);
  set (1, 39.75);
  set (2, 44.25);
  set (3, .29);
  set (0, 44.25);
  set (2, 33.5);
  const std::array expected{ 44.25f, 39.75f, 33.5f, .29f };
  for (std::size_t i = 0; i < keys.size (); ++i)
    if (read ().get (keys[i]) != expected[i])
      return 2;

  bauhaus::reset (controls[2]);
  if (read ().get (keys[2]) != 0.f || read ().get (keys[0]) != expected[0]
      || read ().get (keys[3]) != expected[3])
    return 3;
  actions.send (editor.id (), undo{});
  panel.refresh (editor.current ()->stack.front ());
  if (gtk_spin_button_get_value (bauhaus::entry (controls[2])) != expected[2])
    return 4;

  const auto before = editor.current ();
  panel.unbind ();
  set (2, 400);
  gtk_window_destroy (window);
  if (editor.current () != before || !doc.save (store, events))
    return 5;
  const auto reopened = document_session::open (store, version);
  if (*reopened.editor.current () != *before)
    return 6;

  save_preset (store, "privacy", { read (), { keys.begin (), keys.end () } });
  auto blank = *reopened.editor.current ();
  blank.stack.front ().params = defaults ("censorize");
  const auto restored = apply_preset (
      std::move (blank), id, load_preset (store, "censorize", "privacy"));
  if (!restored || **restored != *before)
    return 7;
}
