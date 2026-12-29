/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"

using namespace dt;
using namespace dt::cases;

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.profiledefaults", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  desktop d (app, paths.database);
  auto &store = d.store ();
  const auto path = paths.output / "chart.tif";
  write_chart (path);
  const recipe_options automatic{ .automatic = true };
  save_color_preset (store, input_color_panel, "shade",
                     { { .working = DT_COLORSPACE_LIN_REC709 } }, automatic);
  save_color_preset (
      store, output_color_panel, "shade",
      { { .output = output_color{ { DT_COLORSPACE_DISPLAY_P3, "",
                                    DT_INTENT_PERCEPTUAL, 0, 203 } } } },
      automatic);
  import_files (d, { path });
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  const auto id = d.browse ().page (0, 1).rows.front ().id;
  const auto first = read_document (store, id);
  check (first.root->working == DT_COLORSPACE_LIN_REC709
         && first.root->output.type == DT_COLORSPACE_DISPLAY_P3);
  check (d.open (id));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  auto &editor = d.editor ()->current ()->document.editor;
  const auto prior = editor.accepted ();
  for (auto panel : { input_color_panel, output_color_panel })
    save_color_preset (store, panel, "shade", {}, automatic, "shade");
  check (editor.accepted () == prior && *prior == *first.root);
  const auto defaults = [] (const valid_edit &image)
    {
      return image->working == default_working
             && image->output == edit{}.output;
    };
  d.editor ()->reset_history (editor.id (), prior);
  wait ([&] { return !d.busy () && defaults (editor.accepted ()); });
  check (d.run ("undo"));
  wait ([&] { return !d.busy () && *editor.accepted () == *prior; });
  check (d.show ("lighttable"));
  wait ([&] { return !d.editor () && !d.busy (); });
  check (d.browse ().select ({ d.browse ().generation (), id }));
  d.settings ().set_text ("storage", "ask_before_discard", "0");
  const auto before = find_version (store, id)->head;
  check (d.run ("copy_history/discard"));
  wait ([&]
          { return !d.busy () && find_version (store, id)->head != before; });
  check (defaults (read_document (store, id).root));
  check (d.run ("catalog/undo"));
  check (*read_document (store, id).root == *prior);
  d.close ();
  wait ([&] { return !d.window (); });
}
