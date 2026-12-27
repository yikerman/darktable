/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/jobs/export_batch.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using namespace dt::cases;
namespace fs = std::filesystem;

static GtkWidget *
_field (GtkWidget *root, std::string_view name)
{
  auto *label
      = find (root,
              [=] (GtkWidget *w)
                {
                  return GTK_IS_LABEL (w)
                         && name == gtk_label_get_text (GTK_LABEL (w))
                         && gtk_label_get_mnemonic_widget (GTK_LABEL (w));
                });
  check (label);
  return gtk_label_get_mnemonic_widget (GTK_LABEL (label));
}

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.share", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  unsigned submitted = 0;
  {
    catalog_store store (paths.database);
    check (deliver_handoff (
               store, { "share/old/image-1", "pwg.images.addSimple", { 42 } },
               { "pwg.images.addSimple", false,
                 [&] (const handoff_request &, std::stop_token)
                   {
                     ++submitted;
                     return handoff_status::unknown;
                   } })
           == handoff_status::unknown);
  }
  desktop d (app, paths.database);
  wait ([&] { return !d.busy (); });
  check (submitted == 1 && posted (d, "share/old/image-1"));
  const auto first = paths.home / "a.tif", second = paths.home / "b.tif";
  write_chart (first);
  write_chart (second, 3);
  const auto ids = import_photos (
      d.store (), d.events (),
      std::array{ prepare_import (first), prepare_import (second) });
  wait ([&] { return !d.busy (); });
  auto choose = [&] (unsigned i)
    { check (d.browse ().select ({ d.browse ().generation (), ids[i] })); };
  const auto prepare = [&] (unsigned mode)
    {
      choose (0);
      check (d.run ("export/options"));
      wait ([] { return window ("export photographs"); });
      auto *dialog = GTK_WIDGET (window ("export photographs"));
      gtk_editable_set_text (GTK_EDITABLE (_field (dialog, "folder")),
                             paths.output.c_str ());
      gtk_drop_down_set_selected (
          GTK_DROP_DOWN (_field (dialog, "target storage")), mode);
      choose (1);
      click (dialog, "export");
      wait ([] { return window ("share photographs"); });
      auto *confirm = GTK_WIDGET (window ("share photographs"));
      check (gtk_drop_down_get_selected (
                 GTK_DROP_DOWN (_field (confirm, "destination")))
             == mode - 1);
      check (fs::is_empty (paths.output));
      return confirm;
    };
  for (auto target : { 2u, 3u, 4u })
    {
      auto *dialog = prepare (target);
      click (dialog, "cancel");
      wait ([] { return !window ("share photographs"); });
      check (fs::is_empty (paths.output));
    }
  auto *dialog = prepare (1);
  click (dialog, "create gallery");
  wait ([&] { return button (dialog, "close"); }, 10);
  check (fs::is_regular_file (paths.output / "a.jpg")
         && fs::is_regular_file (paths.output / "index.html")
         && !fs::exists (paths.output / "b.jpg"));
  click (dialog, "close");
  check (d.run ("export"));
  wait ([&] { return !d.busy (); });
  check (submitted == 1
         && fs::is_regular_file (paths.home / "darktable_exported" / "b.jpg")
         && unresolved_handoffs (d.store ()).size () == 1);
}
