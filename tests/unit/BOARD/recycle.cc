/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_schema/locations.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/dtgtk/thumbtable.hpp"

using namespace dt;
using namespace dt::cases;

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto file = paths.home / "row.tif";
  write_chart (file);
  const auto first = import_source (store, events, file);
  const auto second = duplicate_version (store, events, first);
  change_facts (store, events, std::array{ first },
                { .rating = 4, .labels = { { 3, true } } });
  change_facts (store, events, std::array{ second }, { .rejected = true });
  std::vector ids{ first, second };
  {
    catalog_write tx (store);
    for (int i = 2; i < 10000; ++i)
      ids.push_back (
          catalog_detail::duplicate (tx, ids[(i / 4) * 2 + i % 2], false));
    tx.commit ();
  }
  browse_session b;
  b.refresh (store);
  check (b.size () == 10000);
  work_queue queue;
  queue.close ();
  thumb_table table (b, queue, {}, [] (version_id) {});
  table.show ({ board_layout::grid, 25 });
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_default_size (window, 900, 700);
  gtk_window_set_child (window, table.widget ());
  gtk_window_present (window);
  for (int i = 0; i < 10000; i += 25)
    {
      if (i)
        check (table.step (25));
      gtk_test_widget_wait_for_draw (table.widget ());
      for (int j = i; j < i + 25; ++j)
        {
          auto *picture = table.picture (ids[j]);
          check (picture);
          auto *marks = gtk::attached<thumbnail_overlay> (
              gtk_widget_get_next_sibling (GTK_WIDGET (picture)));
          check (marks && marks->row.id == ids[j]
                 && marks->row.rejected == bool (j % 2));
          check (j % 2 ? marks->row.labels.empty ()
                       : marks->row.rating == 4
                             && marks->row.labels == std::set{ 3 });
        }
    }
  gtk_window_destroy (window);
}
