/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/dtgtk/thumbtable.hpp"
#include "ui/gui/desktop/theme.h"

using namespace dt;

int
main ()
{
  gtk_init ();
  if (auto error = apply_theme (gdk_display_get_default ()); !error.empty ())
    g_error ("%s", error.c_str ());
  cases::profile paths;
  catalog_store store (paths.database);
  edit_events events;
  const auto a = paths.home / "sky.tif", b = paths.home / "orchard.dng";
  cases::write_chart (a);
  cases::write_bayer (b);
  auto ids = import_photos (
      store, events, std::array{ prepare_import (a), prepare_import (b) });
  ids.push_back (duplicate_version (store, events, ids[1]));
  ids.push_back (duplicate_version (store, events, ids[0]));

  browse_session session;
  session.refresh (store);
  const auto original = session.page (0, 4);
  session.select (original.cell (0));
  std::promise<void> release;
  auto gate = release.get_future ().share ();
  work_queue workers (2);
  auto load = [&, gate] (const browse_page &row, int edge, std::stop_token)
    {
      auto reader = catalog_store::read_only (paths.database);
      auto ticket
          = capture_thumbnail (reader, row, 0, thumbnail_kind::edited, edge,
                               bind_target ({ DT_COLORSPACE_LIN_REC709, "",
                                              DT_INTENT_PERCEPTUAL, 0, 203 }));
      if (row.cell (0) == original.cell (0))
        gate.wait ();
      return render_thumbnail (ticket);
    };
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_default_size (window, 740, 580);
  thumb_table table (session, workers, load, [] (version_id) {});
  gtk_window_set_child (window, table.widget ());
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (table.widget ());
  const bool pending = table.busy ();
  change_facts (store, events, std::array{ ids[0] }, { .rejected = true });
  session.refresh (store, { .hide_rejected = true });
  table.refresh ();
  release.set_value ();
  gtk_test_widget_wait_for_draw (table.widget ());
  while (table.busy ())
    g_main_context_iteration (nullptr, true);
  if (!pending || table.picture (ids.front ()) || table.rows ().size () != 3
      || session.anchor () != ids[1])
    return 1;
  auto *picture = table.picture (ids[1]);
  if (!picture)
    return 2;
  auto *texture = gtk_picture_get_paintable (picture);
  if (!texture || gdk_paintable_get_intrinsic_width (texture) != 3
      || gdk_paintable_get_intrinsic_height (texture) != 5)
    return 3;

  auto current = session.page (0, 3);
  session.select (current.cell (0));
  session.select (current.cell (1), selection_mode::extend);
  const auto frozen = session.freeze ();
  table.cull (2);
  if (table.rows ().size () != 2 || table.rows ()[0].id != ids[2])
    return 4;
  if (table.step (1) || session.anchor () != ids[2]
      || table.rows ()[1].id != ids[3] || !table.step (-1) || table.step (-1)
      || session.anchor () != ids[1] || table.rows ()[0].id != ids[1]
      || table.rows ()[1].id != ids[2])
    return 5;
  if (frozen.versions != std::vector{ ids[1], ids[2] }
      || session.current (original.cell (1)))
    return 6;
  table.cull (0);
  while (table.busy ())
    g_main_context_iteration (nullptr, true);
  gtk_window_destroy (window);
}
