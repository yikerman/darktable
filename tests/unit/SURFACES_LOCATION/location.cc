/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/map_regions.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include <algorithm>

using namespace dt;
using namespace dt::cases;

static bool
_choose (desk &d, const char *command)
{
  auto *toggle = button (GTK_WIDGET (d.window ()), "find location");
  check (toggle);
  auto *header = gtk_widget_get_parent (gtk_widget_get_parent (toggle));
  auto *more = gtk_widget_get_last_child (header);
  g_signal_emit_by_name (more, "clicked");
  auto *menu
      = find (more, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (menu);
  return activate_preset (GTK_POPOVER (menu), command);
}

int
main ()
{
  cases::profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.surfaceslocation", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  const auto area = geo::save_region (
      d.store (), d.events (),
      { "existing", geo::shape::rectangle, { { 1, 2 }, { 2, 3 } } });
  check (d.show ("map") && !d.panels ().widget ("location"));
  wait ([&] { return button (GTK_WIDGET (d.window ()), "find location"); });
  check (!_choose (d, "store new preset..."));
  auto *panel = d.panels ().widget ("location");
  check (panel && !gtk_widget_get_mapped (panel));
  check (d.panels ().reveal ("location"));
  wait ([&] { return gtk_widget_get_mapped (panel); });
  auto *entry = find (panel, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (entry);
  gtk_editable_set_text (GTK_EDITABLE (entry), "51.5, -0.12");
  g_signal_emit_by_name (entry, "activate");
  check (button (panel, "51.5,-0.12"));
  check (_choose (d, "store new preset..."));
  wait ([] { return window ("edit preset"); });
  auto *dialog = GTK_WIDGET (window ("edit preset"));
  auto *name = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
  check (name);
  gtk_editable_set_text (GTK_EDITABLE (name), "London");
  click (dialog, "save");
  check (saved_settings (d.store (), "location").contains ("London"));
  check (_choose (d, "reset"));
  check (!*gtk_editable_get_text (GTK_EDITABLE (entry))
         && !button (panel, "51.5,-0.12")
         && !_choose (d, "update preset London"));

  save_setting (
      d.store (), "location", "district",
      "('district', '51.5,-0.12', ['51.4,-0.14', '51.4,-0.1', '51.6,-0.12'])");
  check (d.show ("lighttable") && d.show ("map"));
  check (d.panels ().reveal ("location"));
  panel = d.panels ().widget ("location");
  wait ([&] { return panel && gtk_widget_get_width (panel) > 0; });
  check (_choose (d, "London"));
  check (button (panel, "51.5,-0.12"));
  check (_choose (d, "district") && button (panel, "district\n51.5,-0.12"));
  check (_choose (d, "edit this preset..."));
  wait ([] { return window ("edit preset"); });
  click (GTK_WIDGET (window ("edit preset")), "cancel");
  const auto areas = geo::regions (d.store ());
  check (areas.size () == 1 && areas.front ().id == area.id
         && areas.front ().value == area.value);
  check (d.panels ().reveal ("map_locations"));
  auto *locations = d.panels ().widget ("map_locations");
  wait ([&] { return button (locations, "create"); });
  click (locations, "create");
  const auto with_district = geo::regions (d.store ());
  const auto district
      = std::ranges::find_if (with_district, [] (const auto &saved)
                                { return saved.value.name == "district"; });
  const geo::region expected{
    "district",
    geo::shape::polygon,
    { { 51.4, -.14 }, { 51.4, -.1 }, { 51.6, -.12 } }
  };
  check (district != with_district.end () && district->value == expected);
  check (d.history ().undo () && geo::regions (d.store ()).size () == 1);
  check (d.show ("lighttable"));
  wait ([&] { return !d.busy (); });
}
