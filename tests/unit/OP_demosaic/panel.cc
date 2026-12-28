/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "fixtures.h"
#include "ops/demosaic/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/views/darkroom.hpp"

using namespace dt;

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.demosaic",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  {
    catalog_store store (paths.database);
    edit_events events;
    work_queue workers{ 2 };
    cases::write_mosaic (paths.home / "bayer.dng", false);
    cases::write_mosaic (paths.home / "fuji.dng", true);
    const auto files = std::array{ prepare_import (paths.home / "bayer.dng"),
                                   prepare_import (paths.home / "fuji.dng") };
    const auto versions = import_photos (store, events, files);
    darkroom room (app, store, events, workers);
    const auto wait = [&]
      {
        while (room.busy ())
          g_main_context_iteration (nullptr, true);
        if (!room.error ().empty ())
          g_error ("%s", room.error ().c_str ());
      };
    const auto demosaic = [&] () -> const instance &
      {
        return cases::step<demosaic_settings> (
            *room.current ()->document.editor.current ());
      };
    const auto open = [&] (int which)
      {
        if (!room.open (versions.at (which)))
          g_error ("cannot open test original");
        wait ();
        return GTK_DROP_DOWN (room.panels ()->control (demosaic ().id));
      };
    const auto settings
        = [&] { return demosaic ().params.as<demosaic_settings> (); };
    auto *bayer = open (0);
    if (!bayer || settings ().method != reconstruction::rcd
        || gtk_drop_down_get_selected (bayer) != 3)
      return 2;
    gtk_drop_down_set_selected (bayer, 1);
    wait ();
    if (settings ().method != reconstruction::amaze)
      return 3;
    g_object_ref (bayer);
    auto *xtrans = open (1);
    if (!xtrans || gtk_drop_down_get_selected (xtrans) != 1
        || settings ().method != reconstruction::markesteijn)
      return 4;
    gtk_drop_down_set_selected (bayer, 2);
    g_object_unref (bayer);
    if (settings ().method != reconstruction::markesteijn)
      return 5;
    auto &editor = room.current ()->document.editor;
    const auto id = demosaic ().id;
    const auto before = editor.current ();
    const auto prior = editor.revisions ().size ();
    auto invalid = settings ();
    invalid.method = reconstruction::ppg;
    auto &actions = room.current ()->actions;
    if (actions.send (editor.id (), replace_settings{ id, invalid })
            != action_result::rejected
        || editor.current () != before || editor.revisions ().size () != prior)
      return 6;
    gtk_drop_down_set_selected (xtrans, 2);
    wait ();
    if (settings ().method != reconstruction::markesteijn3
        || editor.revisions ().size () != prior + 1)
      return 7;
    if (!room.panels ()->reset (id)
        || settings ().method != reconstruction::markesteijn)
      return 8;
    actions.send (editor.id (), undo{});
    if (gtk_drop_down_get_selected (xtrans) != 2 || !room.save ())
      return 9;
    bayer = open (0);
    if (gtk_drop_down_get_selected (bayer) != 1
        || settings ().method != reconstruction::amaze)
      return 10;
    bauhaus::reset (GTK_WIDGET (bayer));
    wait ();
    if (settings ().method != reconstruction::rcd)
      return 11;
    xtrans = open (1);
    if (gtk_drop_down_get_selected (xtrans) != 2
        || settings ().method != reconstruction::markesteijn3)
      return 12;
    bauhaus::reset (GTK_WIDGET (xtrans));
    wait ();
    if (settings ().method != reconstruction::markesteijn)
      return 13;
  }
  g_object_unref (app);
}
