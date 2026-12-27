/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "fixtures.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

using namespace dt;

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.sensors",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  {
    catalog_store store (paths.database);
    edit_events events;
    work_queue workers{ 2 };
    cases::write_sensor (paths.home / "four.dng", { input_kind::four_color });
    cases::write_sensor (paths.home / "gray.dng", { input_kind::monochrome });
    const auto files = std::array{ prepare_import (paths.home / "four.dng"),
                                   prepare_import (paths.home / "gray.dng") };
    const auto versions = import_photos (store, events, files);
    darkroom room (app, store, events, workers);
    const auto wait = [&]
      {
        while (room.busy ())
          g_main_context_iteration (nullptr, true);
        if (!room.error ().empty ())
          g_error ("%s", room.error ().c_str ());
      };
    const auto method = [&]
      {
        for (const auto &item :
             room.current ()->document.editor.current ()->stack)
          if (const auto d = item.params.find<demosaic_settings> ())
            return std::pair{ item.id, *d };
        g_error ("missing demosaic");
      };
    const auto open = [&] (int which)
      {
        if (!room.open (versions.at (which)))
          g_error ("cannot open test original");
        wait ();
        return GTK_DROP_DOWN (room.panels ()->control (method ().first));
      };
    const auto choices = [] (GtkDropDown *list)
      { return g_list_model_get_n_items (gtk_drop_down_get_model (list)); };

    auto *four = open (0);
    if (!four || choices (four) != 3
        || method ().second.method != reconstruction::vng4)
      return 2;
    gtk_drop_down_set_selected (four, 2);
    wait ();
    if (method ().second.method != reconstruction::photosites)
      return 3;
    if (!room.panels ()->reset (method ().first)
        || method ().second.method != reconstruction::vng4)
      return 4;
    wait ();
    auto *gray = open (1);
    if (!gray || choices (gray) != 1
        || method ().second.method != reconstruction::monochrome)
      return 5;

    // reset restores the monochrome exposure defaults
    auto &image = *room.current ();
    const auto exposure = [&] () -> const instance &
      {
        return cases::step<exposure_settings> (
            *image.document.editor.current ());
      };
    const auto target = exposure ().id;
    auto changed = exposure ().params.as<exposure_settings> ();
    changed.ev = 1;
    image.actions.send (image.document.editor.id (),
                        replace_settings{ target, changed });
    if (!room.panels ()->reset (target))
      return 6;
    const auto e = exposure ().params.as<exposure_settings> ();
    if (e.ev != 0 || e.black != 0 || !e.compensate_bias)
      return 7;
    wait ();
  }
  g_object_unref (app);
}
