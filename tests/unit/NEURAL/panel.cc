/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/preferences_ai.hpp"
#include "ui/libs/file_jobs.hpp"

#include <fstream>

using namespace dt;
using namespace dt::cases;

int
main (int argc, char **)
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.neural", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  cases::desktop d (app, paths.database);
  check (!neural::preferences (d.settings ()).enabled);
  check (neural::alignment (d.settings ()) == hdr_settings{});
  const auto input = paths.output / "frame.dng";
  const bool xtrans = argc > 1;
  if (xtrans)
    write_mosaic (input, true);
  else
    write_sensor (input, { .kind = input_kind::bayer });
  import_files (d, { input });
  wait ([&] { return !d.busy () && d.browse ().size () == 1; }, 15);
  auto source = d.browse ().page (0, 1).cell (0).id;
  check (d.browse ().select ({ d.browse ().generation (), source }));
  check (d.panels ().reveal ("image"));
  auto *images = d.panels ().widget ("image");
  wait (
      [&]
        {
          return button (images, "create HDR")
                 && gtk_widget_is_sensitive (button (images, "create HDR"));
        });
  click (images, "create HDR");
  wait (
      [&]
        {
          return !d.busy ()
                 && std::filesystem::exists (paths.output / "frame-hdr.dng");
        },
      15);
  check (!location_versions (d.store (), paths.output / "frame-hdr.dng")
              .empty ());
  auto preferences = [&]
    {
      check (d.run ("preferences"));
      wait ([] { return window ("preferences"); });
      return GTK_WIDGET (window ("preferences"));
    };
  if (!ai::inference_available ())
    {
      auto *dialog = preferences ();
      check (find (dialog,
                   [] (GtkWidget *w)
                     {
                       return GTK_IS_LABEL (w)
                              && !g_strcmp0 (
                                  gtk_label_get_text (GTK_LABEL (w)),
                                  "ONNX Runtime support not built");
                     }));
      click (dialog, "cancel");
      return 0;
    }
  auto dir = paths.home / "package";
  std::filesystem::create_directory (dir);
  std::ofstream (dir / "config.json")
      << R"({"id":"raw","task":"rawdenoise","version":"1","license":"CC0","attributes":{"input_sizes":[128]}})";
  const auto graph = xtrans ? "model_xtrans.onnx" : "model_bayer.onnx";
  std::filesystem::copy_file (std::filesystem::path (DT_NETWORKS) / graph,
                              dir / graph);
  ai::install (neural::preferences (d.settings ()).folder, dir);
  auto *dialog = preferences ();
  auto *enable = find (dialog,
                       [] (GtkWidget *w)
                         {
                           return GTK_IS_CHECK_BUTTON (w)
                                  && !g_strcmp0 (gtk_check_button_get_label (
                                                     GTK_CHECK_BUTTON (w)),
                                                 "enable AI features");
                         });
  check (enable);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (enable), true);
  click (dialog, "apply");
  check (neural::preferences (d.settings ()).enabled);
  dialog = preferences ();
  wait ([&] { return button (dialog, "verify"); });
  click (dialog, "verify");
  wait (
      [&]
        {
          return find (dialog,
                       [] (GtkWidget *w)
                         {
                           return GTK_IS_LABEL (w)
                                  && !g_strcmp0 (
                                      gtk_label_get_text (GTK_LABEL (w)),
                                      "model verified");
                         });
        });
  click (dialog, "cancel");
  d.browse ().clear_selection ();
  check (d.browse ().select ({ d.browse ().generation (), source }));
  check (d.panels ().reveal ("neural_restore"));
  auto *panel = d.panels ().widget ("neural_restore");
  wait (
      [&]
        {
          return button (panel, "process")
                 && gtk_widget_is_sensitive (button (panel, "process"));
        },
      15);
  click (panel, "process");
  wait (
      [&]
        {
          return !d.busy ()
                 && std::filesystem::exists (paths.output
                                             / "frame_raw-denoise.dng");
        },
      15);
  check (
      !location_versions (d.store (), paths.output / "frame_raw-denoise.dng")
           .empty ());
  const auto dng = decode_source (
      pinned_source::read (paths.output / "frame_raw-denoise.dng").value ());
  check (dng.facts.kind ()
         == (xtrans ? input_kind::linear_raw : input_kind::bayer));
}
