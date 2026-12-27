/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/export_batch.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/profile.h"
#include <exiv2/exiv2.hpp>
#include <sqlite3.h>

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

static void
_cli (const fs::path &catalog, version_id id, const char *action)
{
  int status;
  const auto command
      = std::format ("'{}' {} '{}' {} --preset small", DT_CLI_PATH, action,
                     catalog.string (), id.value);
  check (g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                    &status, nullptr)
         && status == 0);
}

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.delivery", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto file = paths.home / "photo.tif";
  write_chart (file);
  desktop d (app, paths.database);
  auto idle = [&] { wait ([&] { return !d.busy (); }, 15); };
  idle ();
  const auto ids = import_photos (d.store (), d.events (),
                                  std::array{ prepare_import (file) });
  change_facts (d.store (), d.events (), ids,
                { .rating = 3,
                  .metadata = { { "title", "private title" },
                                { "creator", "Ana" },
                                { "gps", "47,8" } } });
  auto settings = default_export ();
  settings.size = { size_unit::pixels, 4, 0 };
  settings.pattern
      = (paths.output / "$(WIDTH.EXPORT)x$(HEIGHT.EXPORT)").string ();
  const std::string group = "plugins/lighttable/export";
  d.settings ().set_text (group, "current", encode_export (settings));
  idle ();
  check (d.browse ().select ({ d.browse ().generation (), ids.front () }));
  idle ();
  sqlite3 *lock = nullptr;
  check (sqlite3_open (paths.database.c_str (), &lock) == SQLITE_OK);
  check (sqlite3_exec (lock, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr)
         == SQLITE_OK);
  const auto start = g_get_monotonic_time ();
  check (d.run ("export"));
  check (g_get_monotonic_time () - start < 300 * G_TIME_SPAN_MILLISECOND);
  const auto jobs = d.jobs ().entries ();
  check (jobs.size () == 1);
  d.jobs ().cancel (jobs.front ().id);
  check (sqlite3_exec (lock, "COMMIT", nullptr, nullptr, nullptr)
         == SQLITE_OK);
  sqlite3_close (lock);
  idle ();
  check (fs::is_empty (paths.output));
  check (d.run ("export"));
  idle ();
  check (fs::is_regular_file (paths.output / "4x2.jpg"));
  settings = default_export ();
  settings.size = { size_unit::pixels, 4, 0 };
  settings.pattern = (paths.output / "$(TITLE-public)").string ();
  settings.formulas.emplace ("Xmp.photoshop.Credit", "$(TITLE-anonymous)");
  const auto saved = encode_export (settings);
  save_setting (d.store (), "export", "small", saved);
  save_setting (d.store (), "export", "other", saved);
  d.settings ().set_text (group, "pixel_interpolator", "bilinear");
  d.settings ().set_text ("plugins/lighttable/metadata", "fields",
                          "[('title', 'title', true, true)]");
  d.settings ().save ();
  idle ();
  check (d.browse ().select ({ d.browse ().generation (), ids.front () }));
  check (d.panels ().reveal ("export"));
  const auto position = [&] (const char *name, panel_side side)
    {
      check (std::ranges::any_of (d.panels ().entries (),
                                  [&] (const panel_host::entry &entry)
                                    {
                                      return entry.spec->name
                                                 == std::string_view (name)
                                             && entry.spec->side == side
                                             && entry.shown;
                                    }));
    };
  position ("export", panel_side::right);
  auto *panel = d.panels ().widget ("export");
  wait ([&] { return button (panel, "export"); });
  auto *header = gtk_widget_get_prev_sibling (gtk_widget_get_parent (panel));
  auto *menu = gtk_widget_get_last_child (header);
  g_signal_emit_by_name (menu, "clicked");
  auto *popup
      = find (menu, [] (GtkWidget *w) { return GTK_IS_POPOVER_MENU (w); });
  check (popup && activate_preset (GTK_POPOVER (popup), "small"));
  check (decode_export (d.settings ().text (group, "current")).pattern
         == settings.pattern);
  check (d.run ("export"));
  idle ();
  const auto first = paths.output / "public.jpg",
             second = paths.output / "public_01.jpg";
  check (fs::exists (first) && !fs::exists (file.string () + ".xmp"));
  _cli (paths.database, ids.front (), "--export");
  check (pinned_source::read (first)->id ()
         == pinned_source::read (second)->id ());
  auto image = Exiv2::ImageFactory::open (first.string ());
  image->readMetadata ();
  check (!image->xmpPacket ().contains ("private title")
         && !image->xmpPacket ().contains ("GPS")
         && image->xmpPacket ().contains ("anonymous"));
  _cli (paths.database, ids.front (), "--write-xmp");
  auto xml = Exiv2::ImageFactory::open (file.string () + ".xmp");
  xml->readMetadata ();
  check (xml->xmpData ()["Xmp.xmp.Rating"].toInt64 () == 3
         && !xml->xmpPacket ().contains ("private title"));
  fs::remove (file.string () + ".xmp");
  check (d.run ("export/xmp"));
  idle ();
  check (fs::exists (file.string () + ".xmp"));
  const auto expand = [] (GtkWidget *root)
    {
      auto *group = find (
          root,
          [] (GtkWidget *w)
            {
              return GTK_IS_EXPANDER (w)
                     && !g_strcmp0 (gtk_expander_get_label (GTK_EXPANDER (w)),
                                    "multi-preset export");
            });
      check (group);
      gtk_expander_set_expanded (GTK_EXPANDER (group), true);
    };
  const auto row = [] (GtkWidget *root, const char *name)
    {
      auto *widget
          = find (root,
                  [&] (GtkWidget *w)
                    {
                      return GTK_IS_CHECK_BUTTON (w)
                             && !g_strcmp0 (gtk_check_button_get_label (
                                                GTK_CHECK_BUTTON (w)),
                                            name);
                    });
      check (widget);
      return GTK_CHECK_BUTTON (widget);
    };
  expand (panel);
  for (auto name : { "small", "other" })
    gtk_check_button_set_active (row (panel, name), true);
  check (d.open (ids.front ()));
  idle ();
  check (d.panels ().reveal ("darkroom_export"));
  position ("darkroom_export", panel_side::left);
  auto *dark = d.panels ().widget ("darkroom_export");
  wait ([&] { return button (dark, "export"); });
  expand (dark);
  for (auto name : { "small", "other" })
    check (gtk_check_button_get_active (row (dark, name)));
  wait ([&] { return button (dark, "start batch export"); });
  click (dark, "start batch export");
  idle ();
  check (fs::exists (paths.output / "public_02.jpg")
         && fs::exists (paths.output / "public_03.jpg"));
  d.settings ().set_text (group, "pixel_interpolator", "lanczos3");
  d.settings ().save ();
  _cli (paths.database, ids.front (), "--export");
  const auto alternate = pinned_source::read (paths.output / "public_04.jpg");
  check (alternate && alternate->id () != pinned_source::read (first)->id ());
}
