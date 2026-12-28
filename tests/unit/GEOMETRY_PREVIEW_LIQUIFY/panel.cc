/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/crop/settings.h"
#include "ops/liquify/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/presets.hpp"

using namespace dt;
using cases::check;
using cases::wait;

int
main ()
{
  cases::profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.liquify", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers{ 2 };
  const auto file = paths.output / "liquify.tif";
  cases::write_chart (file);
  const auto id = import_source (store, events, file);
  auto saved = document_session::open (store, id);
  auto image = *saved.editor.current ();
  constexpr instance_id warp{ 1 }, crop{ 2 };
  image.stack
      = { { warp, ops::liquify_settings{} }, { crop, crop_settings{} } };
  saved.editor.apply (cases::valid (image));
  check (saved.save (store, events));

  darkroom room (app, store, events, workers);
  check (room.open (id));
  wait ([&] { return room.current () && !room.busy (); });
  auto &doc = room.current ()->document;
  auto *window = GTK_WIDGET (room.window ());
  const auto button = [&] (const char *label)
    {
      return cases::find (
          window,
          [&] (GtkWidget *w)
            {
              return GTK_IS_BUTTON (w) && gtk_widget_get_mapped (w)
                     && !g_strcmp0 (gtk_widget_get_tooltip_text (w), label);
            });
    };
  check (room.panels ()->focus (warp));
  wait ([&] { return button ("blending and masks"); });
  g_signal_emit_by_name (button ("blending and masks"), "clicked");
  wait ([&] { return button ("reverse"); });
  auto *mode = gtk_widget_get_parent (button ("reverse"));
  auto *opacity = bauhaus::entry (gtk_widget_get_next_sibling (mode));
  gtk_spin_button_set_value (opacity, 25);
  wait (
      [&]
        {
          return doc.editor.current ()->stack.front ().opacity == .25f
                 && !doc.editor.dragging ();
        });

  for (auto target : { warp, crop })
    {
      edit_preset (window, store, doc.editor.current (), target,
                   doc.resources);
      wait ([] { return cases::window ("edit preset"); });
      auto *dialog = cases::window ("edit preset");
      const auto *blend
          = cases::find (GTK_WIDGET (dialog),
                         [] (GtkWidget *w)
                           {
                             return GTK_IS_CHECK_BUTTON (w)
                                    && !g_strcmp0 (gtk_check_button_get_label (
                                                       GTK_CHECK_BUTTON (w)),
                                                   "blending and masks");
                           });
      check (bool (blend) == (target == warp));
      gtk_window_destroy (dialog);
    }
}
