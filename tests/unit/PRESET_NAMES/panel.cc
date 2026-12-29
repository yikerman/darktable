/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/module_header.hpp"
#include "ui/libs/file_jobs.hpp"

using namespace dt;
using namespace dt::cases;

static void
_verify (const valid_edit &root, bool automatic)
{
  const auto &item = step<demosaic_settings> (*root);
  const auto settings = item.params.as<demosaic_settings> ();
  check (settings.method == reconstruction::markesteijn_dual
         && settings.dual_threshold == .61f);
  check (item.name == (automatic ? "cross sensor" : "") && !item.name_edited);
  const auto &disabled = step<exposure_settings> (*root);
  check (!disabled.enabled && disabled.name == "sky" && disabled.name_edited
         && disabled.params.get ("ev") == 2);
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.names", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database, paths.config / "prefs.ini",
             [] (settings_store &s) { s.set (automatic_name, false); });
  const auto src = paths.output / "source.dng",
             dst = paths.output / "target.dng";
  write_mosaic (src, false);
  write_mosaic (dst, true);
  auto authored = *prepare_import (src).defaults;
  auto &row = step<demosaic_settings> (authored);
  row.params = demosaic_settings{ .method = reconstruction::rcd_dual,
                                  .dual_threshold = .61f };
  save_preset (d.store (), "cross sensor",
               capture_preset (valid (authored), row.id,
                               { "method", "dual_threshold" }, false),
               {}, { .automatic = true });
  save_preset (d.store (), "bright",
               { exposure_settings{ 2 }, { "ev" }, false, {}, "sky" }, {},
               { .automatic = true });
  import_files (d, { dst });
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  const auto id = d.browse ().page (0, 1).rows.front ().id;
  const auto read = [&] { return read_document (d.store (), id).root; };
  _verify (read (), false);
  d.change_settings ([] (settings_store &s) { s.set (automatic_name, true); });
  check (d.open (id));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  const auto inspect = [&] (bool automatic)
    {
      wait ([&] { return !d.busy (); });
      _verify (editor.accepted (), automatic);
      const auto target = step<demosaic_settings> (*editor.accepted ()).id;
      check (room.panels ()->focus (target));
      auto *heading
          = find (room.page (panel_page::modules),
                  [target] (GtkWidget *w)
                    {
                      const auto *address = gtk::attached<field_address> (w);
                      return GTK_IS_TOGGLE_BUTTON (w) && address
                             && address->id == target && address->key.empty ();
                    });
      check (heading);
      auto *title
          = find (heading, [] (GtkWidget *w) { return GTK_IS_LABEL (w); });
      check (title
             && std::string_view (gtk_label_get_text (GTK_LABEL (title)))
                    == (automatic ? "demosaic - cross sensor" : "demosaic"));
    };
  inspect (false);
  room.reset_history (editor.id (), editor.accepted ());
  inspect (true);
  check (d.run ("undo"));
  inspect (false);
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor () && !d.busy (); });
  _verify (read (), false);
  check (d.browse ().select ({ d.browse ().generation (), id }));
  d.settings ().set_text ("storage", "ask_before_discard", "0");
  const auto before = find_version (d.store (), id)->head;
  check (d.run ("copy_history/discard"));
  wait (
      [&]
        {
          return !d.busy () && find_version (d.store (), id)->head != before;
        });
  _verify (read (), true);
  check (d.run ("catalog/undo"));
  _verify (read (), false);
  d.close ();
  wait ([&] { return !d.window (); });
}
