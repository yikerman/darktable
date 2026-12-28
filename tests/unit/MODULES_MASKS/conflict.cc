/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using namespace dt::cases;

static void
_conflict (GtkApplication *app, const cases::profile &profile,
           const char *name, const char *label, const char *notice)
{
  catalog_store store (profile.home / name);
  edit_events events;
  work_queue workers{ 2 };
  const auto file = profile.output / "sample.tif";
  write_chart (file);
  const auto version = import_source (store, events, file);
  auto saved = document_session::open (store, version);
  auto value = *saved.editor.current ();
  constexpr instance_id id{ 15 };
  constexpr mask_id plane{ 1 };
  value.stack = { { id, defaults (name), true, plane } };
  value.masks.emplace (plane, mask{ id, .5f });
  saved.editor.apply (cases::valid (value));
  check (saved.save (store, events));

  darkroom room (app, store, events, workers);
  check (room.open (version));
  wait ([&] { return !room.busy (); });
  check (room.panels ()->focus (id));
  const auto button_for = [&] (const char *tip)
    {
      auto *w = cases::find (
          GTK_WIDGET (room.window ()),
          [tip] (GtkWidget *w)
            {
              return GTK_IS_BUTTON (w)
                     && !g_strcmp0 (gtk_widget_get_tooltip_text (w), tip);
            });
      check (w);
      return w;
    };
  auto *blend = button_for ("show mask");
  auto *diagnostic = button_for (label);
  const auto options = [&]
    {
      render_options o{};
      adjust_view (room.canvas (), o);
      return o;
    };
  const auto &editor = room.current ()->document.editor;
  const auto root = editor.current ();
  g_signal_emit_by_name (blend, "clicked");
  check (options ().show_mask && options ().plane == plane);
  g_signal_emit_by_name (diagnostic, "clicked");
  const auto blocked = options ();
  check (blocked.show_mask && blocked.plane == plane && !blocked.view);
  check (!gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (diagnostic)));
  check (room.error () == notice);
  g_signal_emit_by_name (blend, "clicked");
  g_signal_emit_by_name (diagnostic, "clicked");
  const auto shown = options ();
  check (!shown.show_mask && shown.view && shown.view->id == id);
  g_signal_emit_by_name (blend, "clicked");
  check (!gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (diagnostic)));
  check (options ().show_mask && !options ().view);
  check (editor.current () == root);
  wait ([&] { return !room.busy (); });
}

int
main ()
{
  cases::profile profile;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.maskconflict", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  constexpr auto notice
      = "cannot display masks when the blending mask is displayed";
  _conflict (app, profile, "colorbalancergb",
             "display the shadows mask over a checkerboard", notice);
  _conflict (app, profile, "contrastntexture",
             "preview the size of the coarse details to adjust", notice);
  _conflict (
      app, profile, "satcurvergb", "display saturation mask",
      "cannot display saturation masks while the blending mask is displayed");
}
