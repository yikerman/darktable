/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/camera.hpp"

#include <cmath>
#include <fstream>

using namespace dt;
using namespace dt::cases;

namespace
{
constexpr auto legacy = "two [columns]";

void
_choose (desk &d, const char *command,
         std::source_location at = std::source_location::current ())
{
  auto *toggle = button (GTK_WIDGET (d.window ()), "print settings");
  check (toggle);
  auto *header = gtk_widget_get_parent (gtk_widget_get_parent (toggle));
  auto *more = gtk_widget_get_last_child (header);
  g_signal_emit_by_name (more, "clicked");
  auto *menu
      = find (more, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (menu && activate_preset (GTK_POPOVER (menu), command), at);
}

GtkWidget *
_dialog (const char *title)
{
  wait ([&] { return window (title); });
  return GTK_WIDGET (window (title));
}

GtkWidget *
_field (GtkWidget *panel, std::string_view label)
{
  auto *field
      = find (panel,
              [=] (GtkWidget *w)
                {
                  if (GTK_IS_EXPANDER (w))
                    gtk_expander_set_expanded (GTK_EXPANDER (w), true);
                  return GTK_IS_LABEL (w)
                         && gtk_label_get_text (GTK_LABEL (w)) == label;
                });
  check (field);
  return gtk_label_get_mnemonic_widget (GTK_LABEL (field));
}

void
_open (desk &d, const std::filesystem::path &image)
{
  const auto ids = import_photos (d.store (), d.events (),
                                  std::array{ prepare_import (image) });
  wait ([&] { return !d.busy (); });
  check (d.browse ().select ({ d.browse ().generation (), ids.front () }));
  check (d.show ("print"));
  wait ([&] { return d.view () == "print" && !d.busy (); });
}
}

int
main ()
{
  profile paths;
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.printpresets", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  if (!printing::pdf_available ())
    return 0;
  printing::service printer{
    [] (std::stop_token)
      {
        return std::vector<printing::printer>{
          { "fake", { { "small", 76.2, 101.6 } }, { { "glossy" } }, 75, true }
        };
      },
    [] (const printing::ticket &, const pinned_asset &,
        std::stop_token) -> handoff_status
      { g_error ("unexpected print submission"); }
  };
  const auto simulated = handoff_part (printer);
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &simulated);

  const auto config_path = paths.home / "studio";
  std::filesystem::create_directory (config_path);
  const auto ini = config_path / "print-gtk4.ini";
  std::ofstream (ini)
      << "[preset two %5Bcolumns%5D]\n"
         "printer=fake\npaper=small (borderless)\nmedium=glossy\n"
         "unit=0\nlink_margins=1\ngrid=12\n"
         "top=8\nright=8\nbottom=8\nleft=8\n"
         "areas=0;0;0.5;1;4;0;0.5;0;0.5;1;4;0;\n";
  const auto image = paths.output / "chart.tif";
  write_chart (image);
  settings_store config (config_path / "desktop-gtk4.ini");
  config.override ("ui/welcomed=1");
  config.override ("backup/days=0");
  config.set_text ("plugins/lighttable", "hide_default_presets", "1");
  const auto near = [] (GtkSpinButton *spin, double expected)
    { return std::abs (gtk_spin_button_get_value (spin) - expected) < .01; };
  {
    desk d (app, { paths.database, config, parts });
    _open (d, image);
    check (!d.panels ().widget ("print_settings"));
    _choose (d, legacy);
    check (saved_settings (d.store (), "print").empty ());
    check (d.panels ().reveal ("print_settings"));
    auto *panel = d.view_tools ();
    wait ([&] { return gtk_widget_get_mapped (panel) && !d.busy (); });
    auto *top = GTK_SPIN_BUTTON (_field (panel, "top margin"));
    auto *width = GTK_SPIN_BUTTON (_field (panel, "width"));
    check (near (top, 8) && near (width, 30.1));
    check (!button (panel, "save preset"));

    gtk_spin_button_set_value (top, 5);
    _choose (d, "store new preset...");
    auto *dialog = _dialog ("edit preset");
    auto *name = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
    check (name
           && std::string_view (gtk_editable_get_text (GTK_EDITABLE (name)))
                  == legacy);
    click (dialog, "save");
    check (saved_settings (d.store (), "print").size () == 1);
    auto *unit = GTK_DROP_DOWN (_field (panel, "unit"));
    auto *grid = GTK_SPIN_BUTTON (_field (panel, "grid spacing"));
    auto *linked = GTK_CHECK_BUTTON (
        find (panel,
              [] (GtkWidget *widget)
                {
                  return GTK_IS_CHECK_BUTTON (widget)
                         && !g_strcmp0 (gtk_check_button_get_label (
                                            GTK_CHECK_BUTTON (widget)),
                                        "link margins");
                }));
    check (linked && gtk_check_button_get_active (linked) && near (grid, 12));
    gtk_drop_down_set_selected (unit, 1);
    gtk_check_button_set_active (linked, false);
    _choose (d, "reset");
    check (gtk_drop_down_get_selected (unit) == 1 && near (top, 1.7)
           && near (width, 4.22) && near (grid, 1)
           && !gtk_check_button_get_active (linked));
    gtk_spin_button_set_value (grid, 2.5);
    _choose (d, legacy);
    check (near (top, .5) && near (width, 3.31) && near (grid, 2.5)
           && gtk_drop_down_get_selected (unit) == 1
           && !gtk_check_button_get_active (linked));

    _choose (d, "edit this preset...");
    dialog = _dialog ("edit preset");
    name = find (dialog, [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
    check (name);
    gtk_editable_set_text (GTK_EDITABLE (name), "catalog layout");
    click (dialog, "save");
    check (!saved_settings (d.store (), "print").contains (legacy));
    _choose (d, legacy);
    check (near (top, 8) && near (grid, 12)
           && gtk_drop_down_get_selected (unit) == 0
           && gtk_check_button_get_active (linked));
    _choose (d, "catalog layout");
    check (near (top, 5));

    _choose (d, legacy);
    gtk_spin_button_set_value (top, 6);
    _choose (d, "store new preset...");
    click (_dialog ("edit preset"), "save");
    check (saved_settings (d.store (), "print").contains (legacy));
    _choose (d, "delete this preset");
    click (_dialog ("delete preset?"), "yes");
    const auto presets = saved_settings (d.store (), "print");
    check (presets.size () == 1 && presets.contains ("catalog layout"));
    _choose (d, legacy);
    check (near (top, 8) && near (width, 30.1));
  }
  check (!std::filesystem::exists (paths.config / "darktable"
                                   / "print-gtk4.ini"));
  g_autoptr (GKeyFile) file = g_key_file_new ();
  check (g_key_file_load_from_file (file, ini.c_str (), G_KEY_FILE_NONE,
                                    nullptr));
  gsize group_count = 0;
  g_auto (GStrv) groups = g_key_file_get_groups (file, &group_count);
  check (group_count == 2
         && g_key_file_get_double (file, "preset two %5Bcolumns%5D", "top",
                                   nullptr)
                == 8);
  {
    desk d (app, { paths.home / "another.db", config, parts });
    _open (d, image);
    _choose (d, legacy);
    check (d.panels ().reveal ("print_settings"));
    check (near (GTK_SPIN_BUTTON (_field (d.view_tools (), "top margin")), 8));
    check (saved_settings (d.store (), "print").empty ());
  }
}
