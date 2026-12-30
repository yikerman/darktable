/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/import_metadata.hpp"

#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

static constexpr const char *add = "add to library", *copy = "copy & import";

static GtkWidget *
_present (desktop &d, bool copying)
{
  check (d.run (copying ? "import/copy" : "import"));
  const auto *title = copying ? copy : add;
  wait ([&] { return window (title); });
  return GTK_WIDGET (window (title));
}

static GtkListView *
_view (GtkWidget *dialog, bool folders)
{
  auto *view
      = find (dialog,
              [folders] (GtkWidget *w)
                {
                  if (!GTK_IS_LIST_VIEW (w))
                    return false;
                  auto *model = gtk_list_view_get_model (GTK_LIST_VIEW (w));
                  return folders ? bool (GTK_IS_SINGLE_SELECTION (model))
                                 : bool (GTK_IS_MULTI_SELECTION (model));
                });
  check (view);
  return GTK_LIST_VIEW (view);
}

static GtkWidget *
_label (GtkWidget *widget, const char *text)
{
  return find (
      widget,
      [text] (GtkWidget *w)
        {
          return GTK_IS_LABEL (w)
                 && g_strcmp0 (text, gtk_label_get_text (GTK_LABEL (w))) == 0;
        });
}

static void
_expect (GtkWidget *dialog, const char *place, const char *root,
         bool folder_selected, const local_files &paths, bool files_selected,
         std::source_location site = std::source_location::current ())
{
  auto *places = GTK_LIST_BOX (
      find (dialog, [] (GtkWidget *w) { return GTK_IS_LIST_BOX (w); }));
  check (places);
  wait (
      [&]
        {
          auto *row = gtk_list_box_get_selected_row (places);
          return place ? row && _label (GTK_WIDGET (row), place) : !row;
        },
      5, site);
  auto *folders
      = GTK_SINGLE_SELECTION (gtk_list_view_get_model (_view (dialog, true)));
  wait (
      [&]
        {
          return folder_selected
                 == (gtk_single_selection_get_selected (folders)
                     != GTK_INVALID_LIST_POSITION);
        },
      5, site);
  if (root)
    wait ([&] { return _label (GTK_WIDGET (_view (dialog, true)), root); }, 5,
          site);
  else
    check (!gtk_single_selection_get_model (folders));

  auto *files
      = GTK_MULTI_SELECTION (gtk_list_view_get_model (_view (dialog, false)));
  auto *listed = GTK_STRING_LIST (gtk_multi_selection_get_model (files));
  wait (
      [&]
        {
          return g_list_model_get_n_items (G_LIST_MODEL (listed))
                 == paths.size ();
        },
      5, site);
  for (const auto &path : paths)
    {
      bool found = false;
      for (guint i = 0; i < paths.size (); ++i)
        if (gtk_string_list_get_string (listed, i) == path)
          {
            found = true;
            check (bool (gtk_selection_model_is_selected (
                       GTK_SELECTION_MODEL (files), i))
                   == files_selected);
          }
      check (found);
    }
  const auto *title = gtk_window_get_title (GTK_WINDOW (dialog));
  check (bool (gtk_widget_is_sensitive (button (dialog, title)))
         == (files_selected && !paths.empty ()));
}

static void
_input (GtkWidget *dialog, const std::string &events)
{
  const auto command
      = std::format ("xdotool search --onlyvisible --name '^{}$' {}",
                     gtk_window_get_title (GTK_WINDOW (dialog)), events);
  int status = 0;
  check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                    &status, nullptr)
         && status == 0);
}

static void
_point (GtkWidget *dialog, GtkWidget *label)
{
  check (label);
  wait ([&] { return gtk_widget_get_width (label) > 0; });
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (label, dialog, &bounds));
  const auto scale = gtk_widget_get_scale_factor (label);
  _input (
      dialog,
      std::format ("windowfocus --sync %1 "
                   "mousemove --window %1 {} {} click 1",
                   int ((bounds.origin.x + bounds.size.width / 2) * scale),
                   int ((bounds.origin.y + bounds.size.height / 2) * scale)));
}

static void
_pictures (desktop &d, const cases::profile &paths, const fs::path &pictures)
{
  auto *dialog = _present (d, false);
  _expect (dialog, "pictures", "Camera Roll", false, {}, false);
  click (dialog, "cancel");
  dialog = _present (d, true);
  _expect (dialog, "pictures", "Camera Roll", false, {}, false);
  _point (dialog, _label (GTK_WIDGET (_view (dialog, true)), "Camera Roll"));
  const local_files sources{ pictures / "pictures.tif" };
  _expect (dialog, "pictures", "Camera Roll", true, sources, true);
  click (dialog, "cancel");
  dialog = _present (d, false);
  _expect (dialog, "pictures", "Camera Roll", true, sources, true);
  click (dialog, add);
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.show ("lighttable"));
  wait ([&] { return d.view () == "lighttable"; });
  dialog = _present (d, false);
  _expect (dialog, "pictures", "Camera Roll", true, sources, false);

  auto *home = _label (dialog, "home");
  _point (dialog, home);
  _expect (dialog, "home", paths.home.filename ().c_str (), false, {}, false);
  click (dialog, "cancel");
  dialog = _present (d, false);
  _expect (dialog, "home", paths.home.filename ().c_str (), false, {}, false);
  check (gtk_widget_child_focus (GTK_WIDGET (_view (dialog, true)),
                                 GTK_DIR_TAB_FORWARD));
  _input (dialog, "windowfocus --sync %1 key Return");
  _expect (dialog, "home", paths.home.filename ().c_str (), true,
           { paths.home / "home.tif" }, true);
  click (dialog, "cancel");
}

int
main (int argc, char **argv)
{
  cases::profile paths;
  const std::string_view variant = argc > 1 ? argv[1] : "configured";
  const auto pictures = paths.home / "Camera Roll";
  if (variant != "unconfigured")
    std::ofstream (paths.config / "user-dirs.dirs")
        << "XDG_PICTURES_DIR=\"$HOME/Camera Roll\"\n";
  if (variant != "missing" && variant != "unconfigured")
    {
      fs::create_directory (pictures);
      write_chart (pictures / "pictures.tif");
    }
  write_chart (paths.home / "home.tif", 3);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.import-place", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  desktop d (app, paths.database, paths.config / "desktop-gtk4.ini",
             [&] (settings_store &s)
               {
                 s.set_text ("ui_last", "setup_import_directory", "1");
                 if (variant == "hidden")
                   s.set_text ("ui_last", "import_dialog_show_pictures", "0");
               });
  wait (
      [&]
        {
          return gtk_widget_get_mapped (GTK_WIDGET (d.window ()))
                 && !d.busy ();
        });

  if (variant == "configured")
    _pictures (d, paths, pictures);
  else
    {
      auto *dialog = _present (d, false);
      _expect (dialog, "home", paths.home.filename ().c_str (), true,
               { paths.home / "home.tif" }, true);
      click (dialog, "cancel");
    }

  d.settings ().set_text ("ui_last", "import_dialog_show_pictures", "0");
  d.settings ().set_text ("ui_last", "import_dialog_show_home", "0");
  d.settings ().set_text ("ui_last", "import_dialog_show_mounted", "0");
  d.settings ().set_text ("ui_last", "import_last_directory", "");
  auto *dialog = _present (d, false);
  _expect (dialog, nullptr, nullptr, false, {}, false);
  click (dialog, "cancel");

  const auto card = paths.home / "card";
  fs::create_directory (card);
  write_chart (card / "excluded.tif", 2);
  const auto chosen = card / "chosen.tif";
  write_chart (chosen, 4);
  show_import (d, true, { chosen });
  wait ([] { return window (copy); });
  dialog = GTK_WIDGET (window (copy));
  _expect (dialog, nullptr, "card", true, { chosen }, true);
  click (dialog, "cancel");
  dialog = _present (d, true);
  _expect (dialog, nullptr, "card", true, { chosen, card / "excluded.tif" },
           true);
  click (dialog, "cancel");
}
