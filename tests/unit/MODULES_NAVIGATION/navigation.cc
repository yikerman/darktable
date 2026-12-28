/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/file_jobs.hpp"

#include <cmath>
#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
GtkWidget *
navigation (desk &d)
{
  GtkWidget *panel = nullptr;
  wait ([&] { return (panel = d.panels ().widget ("navigation")); });
  return panel;
}

int
height (GtkWidget *panel, bool portrait)
{
  auto *picture = GTK_PICTURE (
      find (panel, [] (GtkWidget *w) { return GTK_IS_PICTURE (w); }));
  check (picture);
  wait (
      [&]
        {
          auto *image = GDK_TEXTURE (gtk_picture_get_paintable (picture));
          return image
                 && (gdk_texture_get_height (image)
                     > gdk_texture_get_width (image))
                        == portrait;
        });
  gtk_test_widget_wait_for_draw (panel);
  return gtk_widget_get_height (panel);
}

std::string
move_to (desk &d, GtkWidget *panel, float y)
{
  GtkWidget *root = GTK_WIDGET (d.window ());
  graphene_rect_t region;
  check (gtk_widget_compute_bounds (panel, root, &region));
  const int scale = gtk_widget_get_scale_factor (panel);
  return std::format ("mousemove --window %1 {} {} ",
                      int ((region.origin.x + region.size.width / 2) * scale),
                      int ((region.origin.y + y) * scale));
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.modules-navigation", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto file = paths.home / "orientation.tif";
  write_chart (file);
  {
    desktop d (app, paths.database);
    import_files (d, { file });
    wait ([&] { return !d.busy () && d.browse ().size () == 1; });
    check (d.open (d.browse ().page (0, 1).cell (0).id));
    auto *panel = navigation (d);
    const int landscape = height (panel, false);
    check (d.run ("flip/right"));
    const int portrait = height (panel, true);
    g_print ("scale %d, landscape %d, portrait %d\n",
             gtk_widget_get_scale_factor (panel), landscape, portrait);
    check (landscape == portrait);
    check (landscape == 200);

    auto *canvas = d.editor ()->canvas ();
    set_magnification (canvas, { zoom_mode::fixed, 1024 });
    send (move_to (d, panel, 50) + "click 1");
    wait (
        [&]
          {
            const auto map = canvas_mapping (canvas);
            if (!map)
              return false;
            const auto center
                = map->reverse ({ gtk_widget_get_width (canvas) * .5,
                                  gtk_widget_get_height (canvas) * .5 });
            const double y
                = (center.y - map->bounds.y + .5) / map->bounds.height;
            return std::abs (y - .25) < .007;
          });
    fit_canvas (canvas);

    check (d.run ("flip/left"));
    const int restored = height (panel, false);
    check (restored == landscape);
    g_print ("portrait panning centered at 25%%, restored landscape %d\n",
             restored);

    send (move_to (d, panel, 100)
          + "keydown Shift_L keydown Alt_L click 5 "
            "keyup Alt_L keyup Shift_L");
    wait ([&] { return gtk_widget_get_height (panel) == 201; });

    send (move_to (d, panel, 198) + "mousedown 1 " + move_to (d, panel, 245)
          + "mouseup 1");
    wait ([&] { return gtk_widget_get_height (panel) == 248; });
    g_print ("scroll resized to 201, drag resized to 248\n");
  }
  {
    desktop d (app, paths.database);
    if (!d.editor ())
      check (d.open (d.browse ().page (0, 1).cell (0).id));
    check (height (navigation (d), false) == 248);
    g_print ("restart restored 248\n");
  }
}
