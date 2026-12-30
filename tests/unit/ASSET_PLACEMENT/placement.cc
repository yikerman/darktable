/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"

using namespace dt;
using namespace dt::cases;

static void
_placement (panel_stack &panels, std::string_view name)
{
  check (panels.toggle (name, {}));
  const auto id = panels.focused ().value ();
  auto *source = gtk_widget_get_prev_sibling (panels.field (id, "opacity"));
  auto *x = bauhaus::track (panels.field (id, "xoffset"));
  auto *y = bauhaus::track (panels.field (id, "yoffset"));
  auto *view = gtk_widget_get_ancestor (source, GTK_TYPE_VIEWPORT);
  const auto bounds = [view] (GtkWidget *widget)
    {
      graphene_rect_t rect;
      check (gtk_widget_compute_bounds (widget, view, &rect));
      return rect;
    };
  auto *module = source;
  while (!gtk_widget_has_css_class (module, "module"))
    module = gtk_widget_get_parent (module);
  wait (
      [&]
        {
          return gtk_widget_get_mapped (y) && gtk_widget_get_height (y) > 0
                 && bounds (module).origin.y == 0;
        });
  gtk_test_widget_wait_for_draw (source);
  check (bounds (module).size.width <= gtk_widget_get_width (view));
  const auto grid = GTK_GRID (
      gtk_widget_get_next_sibling (panels.field (id, "scale_svg")));
  constexpr std::array positions{
    "top left",     "top center",  "top right",     "middle left", "center",
    "middle right", "bottom left", "bottom center", "bottom right"
  };
  for (int i = 0; i < 9; ++i)
    {
      auto *cell = gtk_grid_get_child_at (grid, 1 + i % 3, i / 3);
      gtk_test_accessible_assert_role (cell,
                                       GTK_ACCESSIBLE_ROLE_TOGGLE_BUTTON);
      gtk_test_accessible_assert_property (cell, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                           positions[i]);
      check (gtk_widget_get_focusable (cell));
    }
  gtk_test_accessible_assert_property (x, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "x offset");
  gtk_test_accessible_assert_property (y, GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "y offset");
  const auto height = gtk_widget_get_height (view);
  const auto bottom = [&]
    {
      const auto track = bounds (y);
      return track.origin.y + track.size.height;
    };
  // at 1440 by 960, 568e41788a shows watermark Y and part of composite X
  if (name == "watermark")
    {
      check (bottom () <= height);
      auto *rows = GTK_GRID (source);
      for (int i = 0; i < 4; ++i)
        {
          auto *control = gtk_grid_get_child_at (rows, 1, i);
          auto *label = GTK_LABEL (gtk_grid_get_child_at (rows, 0, i));
          check (gtk_label_get_mnemonic_widget (label) == control);
          check (gtk_test_accessible_has_relation (
              GTK_ACCESSIBLE (control), GTK_ACCESSIBLE_RELATION_LABELLED_BY));
        }
      gtk_test_accessible_assert_property (gtk_grid_get_child_at (rows, 2, 0),
                                           GTK_ACCESSIBLE_PROPERTY_LABEL,
                                           "refresh watermarks");
    }
  else
    {
      const auto top = bounds (source);
      check (top.size.width == 150 && top.size.height == 150);
      check (bounds (x).origin.y < height);
    }
  check (gtk_widget_grab_focus (y));
  wait ([&] { return gtk_widget_has_focus (y) && bottom () <= height; });
  check (panels.toggle (name, id));
}

int
main ()
{
  const profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.placement", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                "gtk-font-name", "Noto Sans 10", nullptr);
  desktop d (app, paths.database, paths.config / "layout.ini",
             [] (settings_store &s)
               {
                 s.override ("layout/maximized=0");
                 s.override ("layout/width=1440");
                 s.override ("layout/height=960");
               });
  const auto file = paths.output / "chart.tif";
  write_chart (file);
  const auto version = import_photos (d.store (), d.events (),
                                      std::array{ prepare_import (file) })
                           .front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  for (const bool compact : { false, true })
    {
      d.settings ().set_text ("layout/darkroom", "right_width",
                              compact ? "220" : "289");
      check (apply_theme (gdk_display_get_default (), { .compact = compact })
                 .empty ());
      check (d.open (version));
      wait (
          [&]
            { return d.editor () && d.editor ()->current () && !d.busy (); });
      _placement (*d.editor ()->panels (), "watermark");
      _placement (*d.editor ()->panels (), "overlay");
      check (d.show ("lighttable"));
      wait ([&] { return !d.editor () && !d.busy (); });
    }
  d.close ();
  wait ([&] { return !d.window (); });
}
