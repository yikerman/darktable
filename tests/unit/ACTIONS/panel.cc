/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/photo_groups.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/dialogs.h"
#include "ui/libs/file_jobs.hpp"

using namespace dt;
using namespace dt::cases;

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.actions", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  auto first = paths.home / "first.tif", second = paths.output / "second.tif";
  write_chart (first, 1);
  write_chart (second, 2);
  import_files (d, { first, second });
  wait ([&] { return !d.busy (); });
  auto &b = d.browse ();
  const auto page = b.page (0, 2);
  const auto a = page.cell (0).id, z = page.cell (1).id;
  const auto select
      = [&] (version_id id) { check (b.select ({ b.generation (), id })); };
  const auto facts
      = [&] (version_id id) { return read_facts (d.store (), id); };
  const auto original_rating = facts (a), before = facts (z);
  const auto start = g_get_monotonic_time ();
  select (a);
  check (d.run ("rate/4"));
  select (z);
  check (d.run ("rate/5"));
  g_print ("two ratings in %lld us\n",
           static_cast<long long> (g_get_monotonic_time () - start));
  check (facts (z).rating == 5 && facts (a).rating == 4);
  check (d.shortcut (GDK_KEY_z, GDK_CONTROL_MASK) && facts (z) == before
         && facts (a).rating == 4);
  check (d.shortcut (GDK_KEY_z, GDK_CONTROL_MASK)
         && facts (a) == original_rating && facts (z) == before);
  check (d.shortcut (GDK_KEY_y, GDK_CONTROL_MASK) && facts (a).rating == 4
         && facts (z) == before);
  check (d.shortcut (GDK_KEY_y, GDK_CONTROL_MASK) && facts (z).rating == 5);
  select (a);
  check (d.run ("rate/reject") && d.run ("rate/2"));
  check (d.run ("catalog/undo") && facts (a).rejected
         && facts (a).rating == 4);
  check (d.run ("catalog/undo") && !facts (a).rejected
         && facts (a).rating == 4);
  check (d.run ("label/2") && !d.history ().can_redo ());
  check (d.run ("catalog/undo") && facts (a).labels.empty ());
  wait ([&] { return !d.busy (); });

  check (d.panels ().reveal ("select"));
  auto *selection = d.panels ().widget ("select");
  wait ([&] { return gtk_widget_get_mapped (selection); });
  click (selection, "select all");
  check (b.selection () == std::set{ a, z });
  check (d.shortcut (GDK_KEY_i, GDK_CONTROL_MASK) && b.selection ().empty ());
  check (d.shortcut (GDK_KEY_a, GDK_CONTROL_MASK)
         && b.selection ().size () == 2);
  check (d.run ("select/none") && b.selection ().empty ());
  select (z);
  check (d.run ("select/film_roll") && b.selection () == std::set{ z });
  check (d.panels ().reveal ("image"));
  auto *panel = d.panels ().widget ("image");
  wait ([&] { return gtk_widget_get_mapped (panel); });
  check (d.run ("select/all"));
  check (d.run ("image/group") && read_place (d.store (), z)->leader == a);
  check (d.run ("image/ungroup") && read_place (d.store (), z)->leader == z);
  check (d.run ("catalog/undo") && read_place (d.store (), z)->leader == a);
  check (d.run ("catalog/undo") && read_place (d.store (), z)->leader == z);
  select (a);
  const auto head = find_version (d.store (), a)->head;
  check (d.run ("image/right"));
  wait ([&]
          { return !d.busy () && find_version (d.store (), a)->head != head; },
        15);
  wait ([&] { return b.page (*b.position (a), 1).rows[0].edited; });
  click (selection, "select untouched");
  check (b.selection () == std::set{ z });
  check (d.run ("catalog/undo") && find_version (d.store (), a)->head == head);
  select (a);
  click (panel, "duplicate");
  wait ([&] { return b.size () == 3; });
  const auto copy
      = location_versions (d.store (), *version_location (d.store (), a))
            .back ();
  select (copy);
  check (d.run ("image/delete"));
  wait ([] { return window ("delete image?"); });
  select (z);
  click (GTK_WIDGET (window ("delete image?")), "yes");
  wait ([&] { return b.size () == 2 && !d.jobs ().busy (); });
  check (!find_version (d.store (), copy) && find_version (d.store (), z)
         && find_version (d.store (), a));
  check (std::filesystem::exists (first) && std::filesystem::exists (second));
  check (d.run ("catalog/undo") && find_version (d.store (), copy));
  check (d.run ("catalog/undo") && !find_version (d.store (), copy));
  select (a);
  check (d.run ("image/remove"));
  wait ([] { return window ("remove image?"); });
  select (z);
  click (GTK_WIDGET (window ("remove image?")), "yes");
  check (!find_version (d.store (), a) && find_version (d.store (), z));
  check (d.run ("catalog/undo") && find_version (d.store (), a));
  wait ([&] { return b.size () == 2 && b.position (a); });
  select (z);
  gtk_notebook_set_current_page (GTK_NOTEBOOK (panel), 1);
  auto *ratings = find (panel,
                        [] (GtkWidget *item)
                          {
                            return GTK_IS_CHECK_BUTTON (item)
                                   && !g_strcmp0 (gtk_check_button_get_label (
                                                      GTK_CHECK_BUTTON (item)),
                                                  "ratings");
                          });
  check (ratings && !gtk_check_button_get_active (GTK_CHECK_BUTTON (ratings)));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (ratings), true);
  click (panel, "copy");
  select (a);
  wait (
      [&]
        {
          auto *paste = button (panel, "paste");
          return paste && gtk_widget_is_sensitive (paste);
        });
  click (panel, "paste");
  check (facts (a).rating == 5 && d.run ("catalog/undo")
         && facts (a).rating == 4);
  click (panel, "monochrome");
  check (effective_metadata (d.store (), a).at ("monochrome") == "1");
  check (d.run ("catalog/undo")
         && effective_metadata (d.store (), a).at ("monochrome") == "0");
  const auto path = *version_location (d.store (), z);
  select (z);
  check (d.run ("image/delete"));
  wait ([] { return window ("delete image?"); });
  const auto missing = paths.home / "away.tif";
  std::filesystem::rename (path, missing);
  select (a);
  click (GTK_WIDGET (window ("delete image?")), "yes");
  auto error = []
    {
      wait ([] { return window ("trashing error"); });
      auto *prompt = GTK_WIDGET (window ("trashing error"));
      check (button (prompt, "delete permanently")
             && button (prompt, "remove from library")
             && button (prompt, "skip"));
      check (gtk_window_get_default_widget (GTK_WINDOW (prompt))
             == button (prompt, "abort"));
      return prompt;
    };
  click (error (), "skip");
  check (find_version (d.store (), z) && find_version (d.store (), a)
         && std::filesystem::exists (missing));
  const auto original = *version_location (d.store (), a);
  const auto hidden = paths.home / "other.tif";
  std::filesystem::rename (original, hidden);
  auto remove_both = [&]
    {
      check (d.run ("select/all") && d.run ("image/delete"));
      wait ([] { return window ("delete images?"); });
      click (GTK_WIDGET (window ("delete images?")), "yes");
      return error ();
    };
  auto *prompt = remove_both ();
  auto *remember = find (prompt, [] (GtkWidget *item)
                           { return GTK_IS_CHECK_BUTTON (item); });
  check (remember
         && !gtk_check_button_get_active (GTK_CHECK_BUTTON (remember)));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (remember), true);
  click (prompt, "remove from library");
  wait ([&] { return !d.jobs ().busy () && b.size () == 0; });
  check (!find_version (d.store (), a) && !find_version (d.store (), z));
  check (d.run ("catalog/undo"));
  wait ([&] { return b.size () == 2; });
  b.clear_selection ();
  click (remove_both (), "abort");
  check (find_version (d.store (), z) && find_version (d.store (), a));

  // revoking the next question must keep the previous answer
  b.clear_selection ();
  click (remove_both (), "remove from library");
  error ();
  cancel_dialog (GTK_WIDGET (d.window ()));
  wait ([&] { return !d.busy (); });
  check (!window ("trashing error") && !find_version (d.store (), a)
         && find_version (d.store (), z));
  check (d.run ("catalog/undo"));
  wait ([&] { return b.size () == 2; });

  // a selected version of a shared file comes back from the worker without
  // a question. closing the parent at the next error must keep that removal
  select (a);
  check (d.run ("image/duplicate"));
  wait ([&] { return b.size () == 3; });
  const auto sibling = location_versions (d.store (), original).back ();
  check (sibling != a);
  select (a);
  check (b.select ({ b.generation (), z }, selection_mode::toggle));
  check (d.run ("image/delete"));
  wait ([] { return window ("delete images?"); });
  click (GTK_WIDGET (window ("delete images?")), "yes");
  error ();
  d.close ();
  wait ([&] { return !d.window () && !window ("trashing error"); });
  auto reopened = catalog_store::read_only (paths.database);
  check (!find_version (reopened, a) && find_version (reopened, z)
         && find_version (reopened, sibling));
  std::filesystem::rename (hidden, original);
  std::filesystem::rename (missing, path);
  wait ([&] { return !d.busy (); });
}
