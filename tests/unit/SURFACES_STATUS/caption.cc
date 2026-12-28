/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/catalog_source.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

using namespace dt;
using namespace dt::cases;

static bound_target
_target (dt_colorspaces_color_profile_type_t type, float peak = 203)
{
  return bind_target ({ type, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, peak });
}

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.status", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto file = paths.output / "chart.tif";
  write_chart (file);
  work_queue workers (2);
  edit_events events;
  catalog_store store (paths.database);
  const auto version = import_source (store, events, file);
  darkroom room (app, store, events, workers);
  const auto settle = [&]
    {
      wait ([&] { return !room.busy (); });
      check (room.error ().empty ());
    };
  constexpr auto wide = DT_COLORSPACE_LIN_REC2020;
  room.set_monitor (_target (wide));
  check (room.open (version));
  settle ();
  auto *overlay = GTK_WIDGET (room.canvas_overlay ());
  auto *label = find (overlay,
                      [overlay] (GtkWidget *w)
                        {
                          return GTK_IS_DRAWING_AREA (w)
                                 && gtk_widget_get_parent (w) == overlay;
                        });
  check (label && !gtk_widget_get_visible (label));
  const auto caption = [&] (const char *expected)
    {
      check (gtk_widget_get_visible (label));
      gtk_test_accessible_assert_property (
          label, GTK_ACCESSIBLE_PROPERTY_LABEL, expected);
    };
  const auto output = [&] (bound_target target)
    {
      auto photo = room.current ();
      check (photo->actions.send (
                 photo->document.editor.id (),
                 set_colors{ { .input = input_color{ wide },
                               .output = output_color{ target.settings } } })
             == action_result::changed);
      settle ();
      check (room.view ()->accepted ()->frame->delivery == target);
    };

  for (const auto type :
       { DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020 })
    {
      output (_target (type, 1000));
      caption ("display limited to 203 of 1000 nits");
    }

  room.set_proof (_target (wide, 2000), false, "wide");
  settle ();
  caption ("proof: wide\ndisplay limited to 203 of 1000 nits");
  room.set_proof ({});
  room.set_monitor (_target (DT_COLORSPACE_LIN_REC709, 1000));
  settle ();
  caption ("display gamut exceeded");
  room.set_monitor (_target (DT_COLORSPACE_SRGB));
  settle ();
  caption ("display limited to 203 of 1000 nits\ndisplay gamut exceeded");
  room.set_proof (_target (wide, 406), false, "wide");
  settle ();
  constexpr auto proof = "proof: wide\ndisplay limited to 203 of 406 nits\n"
                         "display gamut exceeded";
  caption (proof);

  const auto previous = room.view ()->accepted ();
  room.set_proof (_target (wide), false, "discarded");
  room.set_proof (_target (DT_COLORSPACE_SRGB), false, "sRGB");
  check (room.view ()->accepted () == previous);
  caption (proof);
  settle ();
  caption ("proof: sRGB");
  room.set_proof ({});
  settle ();
  caption ("display limited to 203 of 1000 nits\ndisplay gamut exceeded");

  room.set_monitor (_target (wide, 1000));
  settle ();
  check (!gtk_widget_get_visible (label));
  room.set_monitor (_target (wide));
  output (_target (DT_COLORSPACE_PQ_REC2020, 205));
  check (!gtk_widget_get_visible (label));
  output (_target (DT_COLORSPACE_PQ_REC2020, 206));
  caption ("display limited to 203 of 206 nits");
  output (_target (DT_COLORSPACE_SRGB));
  check (!gtk_widget_get_visible (label));
}
