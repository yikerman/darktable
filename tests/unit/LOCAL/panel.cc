/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

using namespace dt;

int
main ()
{
  auto *app = gtk_application_new ("org.darktable.test.local",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  {
    cases::profile paths;
    catalog_store store (paths.database);
    edit_events events;
    work_queue workers;
    const auto path = paths.home / "test.tif";
    cases::write_chart (path);
    const auto version
        = import_photos (store, events, std::array{ prepare_import (path) })
              .front ();
    darkroom room (app, store, events, workers);
    auto wait = [&]
      {
        while (room.busy ())
          g_main_context_iteration (nullptr, true);
      };
    if (!room.open (version))
      return 2;
    wait ();
    if (!room.add_operation ("velvia"))
      return 3;
    wait ();
    auto &editor = room.current ()->document.editor;
    auto root = editor.current ();
    auto id = root->stack.back ().id;
    auto *slider = room.panels ()->control (id);
    if (!slider || !room.panels ()->focus (id))
      return 4;
    gtk_spin_button_set_value (bauhaus::entry (slider), 66);
    wait ();
    if (std::get<operation_values> (editor.current ()->stack.back ().params)
            .get ("strength")
        != 66)
      return 5;
    if (!room.panels ()->reset (id) || *editor.current () != *root)
      return 6;
    if (!room.save () || !room.open (version))
      return 7;
    wait ();
    if (*room.current ()->document.editor.current () != *root
        || !room.error ().empty ())
      return 8;
  }
  g_object_unref (app);
}
