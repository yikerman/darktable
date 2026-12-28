/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using namespace dt::cases;

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.surfacesmetadata", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  const auto file = paths.output / "a.tif";
  const auto other = paths.output / "other" / "b.tif";
  std::filesystem::create_directory (other.parent_path ());
  write_chart (file, 1);
  write_chart (other, 2);
  const auto id = import_photos (d.store (), d.events (),
                                 std::array{ prepare_import (file),
                                             prepare_import (other) })
                      .front ();
  wait ([&] { return d.browse ().size () == 2 && !d.busy (); });
  check (d.browse ().select ({ d.browse ().generation (), id }));
  check (d.panels ().reveal ("metadata"));
  auto *panel = d.panels ().widget ("metadata");
  auto *rights
      = find (panel,
              [] (GtkWidget *w)
                {
                  return GTK_IS_TEXT_VIEW (w)
                         && !g_strcmp0 (gtk_widget_get_name (w), "rights");
                });
  check (rights);
  wait ([&] { return gtk_widget_get_height (rights) > 0; });
  auto *field = gtk_widget_get_ancestor (rights, GTK_TYPE_OVERLAY);
  check (field);
  const int short_height = gtk_widget_get_height (field);
  auto *buffer = gtk_text_view_get_buffer (GTK_TEXT_VIEW (rights));
  gtk_text_buffer_set_text (
      buffer,
      "Creative Commons Attribution-NonCommercial-NoDerivs (CC BY-NC-ND)", -1);
  click (panel, "apply");
  d.panels ().update ();
  gtk_test_widget_wait_for_draw (rights);
  check (gtk_widget_get_height (field) == short_height);
  auto *scroll = gtk_scrollable_get_vadjustment (GTK_SCROLLABLE (rights));
  check (gtk_adjustment_get_upper (scroll)
         > gtk_adjustment_get_page_size (scroll));
  check (
      read_facts (d.store (), id).metadata.at ("rights")
      == "Creative Commons Attribution-NonCommercial-NoDerivs (CC BY-NC-ND)");
  const auto jump
      = d.actions ().match ({ GDK_KEY_j, GDK_CONTROL_MASK }, "lighttable");
  check (jump && jump->name == "collect/filmroll" && d.run (*jump));
  wait ([&] { return d.browse ().size () == 1; });
  const auto &rules = d.browse ().filter ().rules;
  check (rules.size () == 1
         && std::get<collection_test> (rules.front ().condition)
                == collection_test{ collection_property::film_roll,
                                    comparison::equal,
                                    file.parent_path ().string () });
  d.panels ().expand ("metadata", false);
  for (int index = 0; index < 64; ++index)
    {
      const auto key = "custom " + std::to_string (index);
      save_setting (d.store (), "metadata_fields", key, key);
    }
  check (d.panels ().reveal ("metadata_view"));
  auto *information = d.panels ().widget ("metadata_view");
  auto *grid
      = find (information, [] (GtkWidget *w) { return GTK_IS_GRID (w); });
  check (grid);
  int content_height, viewport_height;
  gtk_widget_measure (grid, GTK_ORIENTATION_VERTICAL, -1, nullptr,
                      &content_height, nullptr, nullptr);
  gtk_widget_measure (information, GTK_ORIENTATION_VERTICAL, -1, nullptr,
                      &viewport_height, nullptr, nullptr);
  check (content_height > 1000 && viewport_height == 1000);
}
