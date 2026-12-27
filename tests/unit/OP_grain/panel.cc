/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/grain/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/modulegroups.hpp"

#include <cmath>
#include <fstream>

using namespace dt;

int
main ()
{
  const cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 1 };
  if (actions.send (editor.id (), add_instance{ { id, defaults ("grain") } })
      != action_result::changed)
    return 1;

  const auto read = [&]
    {
      return editor.current ()
          ->stack.front ()
          .params.as<ops::grain_settings> ();
    };
  constexpr ops::grain_settings coarse{ float (1200. / 213.2), 64, 42.5f };
  save_preset (store, "coarse film", { coarse, { "scale", "strength" } });
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, GTK_WIDGET (host));
  GtkWidget *coarseness;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    if (!panels.focus (id))
      return 2;
    coarseness = panels.control (id);
    auto *strength = gtk_widget_get_next_sibling (coarseness);
    auto *bias = gtk_widget_get_next_sibling (strength);
    if (!bias || gtk_widget_get_next_sibling (bias)
        || gtk_spin_button_get_digits (bauhaus::entry (coarseness)) != 0)
      return 3;
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (bauhaus::track (coarseness)),
        GTK_ACCESSIBLE_PROPERTY_LABEL, "coarseness");
    gtk_test_accessible_assert_property (
        GTK_ACCESSIBLE (bauhaus::track (bias)), GTK_ACCESSIBLE_PROPERTY_LABEL,
        "mid-tones bias");
    gtk_spin_button_set_value (bauhaus::entry (bias), 42.5);
    for (int iso : { 3200, 800 })
      {
        gtk_spin_button_set_value (bauhaus::entry (coarseness), iso);
        if (read ().scale != float (iso / 213.2)
            || read ().midtones_bias != 42.5f || read ().strength != 25)
          return 3;
        if (!image->document.save (store, events))
          return 4;
        const auto reopened = document_session::open (store, version);
        const auto found = reopened.editor.current ()
                               ->stack.front ()
                               .params.as<ops::grain_settings> ();
        if (found.scale != float (iso / 213.2) || found.midtones_bias != 42.5f
            || found.seed != -1)
          return 5;
      }
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || read ().scale != float (3200. / 213.2)
        || std::abs (gtk_spin_button_get_value (bauhaus::entry (coarseness))
                     - 3200)
               > .001
        || gtk_spin_button_get_value (bauhaus::entry (bias)) != 42.5)
      return 6;
    if (actions.send (editor.id (), redo{}) != action_result::changed
        || read ().scale != float (800. / 213.2))
      return 7;
    bauhaus::reset (coarseness);
    if (read ().scale != float (1600. / 213.2)
        || read ().midtones_bias != 42.5f)
      return 8;
    if (!panels.preset (id, "coarse film")
        || operation_values (read ()) != operation_values (coarse))
      return 9;
    if (!panels.reset (id) || operation_values (read ()) != defaults ("grain"))
      return 10;
    g_object_ref (coarseness);
  }
  const auto before = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (coarseness), 100);
  g_object_unref (coarseness);
  gtk_window_destroy (window);
  if (editor.dragging () || editor.current () != before)
    return 11;
}
