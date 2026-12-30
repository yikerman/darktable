/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/file_jobs.hpp"

#include <algorithm>
#include <format>
#include <fstream>

using namespace dt;
using namespace dt::cases;

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.slide-density", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  desktop d (app, paths.database);
  const auto a = paths.home / "a.ppm", b = paths.home / "b.ppm";
  // each long edge exceeds the window even at twice the display density
  std::ofstream (a, std::ios::binary) << "P6\n4096 128\n255\n"
                                      << std::string (3 * 4096 * 128, 'A');
  std::ofstream (b, std::ios::binary) << "P6\n128 4096\n255\n"
                                      << std::string (3 * 4096 * 128, 'B');
  import_files (d, { a, b });
  auto &browse = d.browse ();
  wait ([&] { return !d.busy () && browse.size () == 2; });
  const auto page = browse.page (0, 2);
  check (browse.select (page.cell (1)) && browse.focus (page.cell (0)));
  check (d.show ("slideshow"));
  auto *window = GTK_WIDGET (d.window ());
  auto *surface = gtk_native_get_surface (GTK_NATIVE (window));
  const auto scale = gtk_widget_get_scale_factor (window);
  check (d.output ().scale == scale);
  auto *picture = GTK_PICTURE (
      find (window, [] (GtkWidget *w)
              { return GTK_IS_PICTURE (w) && gtk_widget_get_mapped (w); }));
  check (picture);
  const auto frame = [&] (const char *name, bool portrait)
    {
      wait (
          [&]
            {
              return !d.busy ()
                     && !g_strcmp0 (gtk_picture_get_alternative_text (picture),
                                    name);
            });
      auto *texture = GDK_TEXTURE (gtk_picture_get_paintable (picture));
      check (texture);
      const int edge = std::max (gdk_surface_get_width (surface),
                                 gdk_surface_get_height (surface));
      check ((portrait ? gdk_texture_get_height (texture)
                       : gdk_texture_get_width (texture))
             == edge * scale);
      return texture;
    };
  frame ("b.ppm", true);
  send ("windowfocus %1 key Left");
  frame ("a.ppm", false);
  const auto resize = [&] (int width)
    {
      send (std::format ("windowsize %1 {} {}", width * scale, 600 * scale));
      wait ([&] { return gdk_surface_get_width (surface) == width; });
    };
  const int width = gdk_surface_get_width (surface);
  resize (width + 80);
  const auto large = gtk::hold (frame ("a.ppm", false));
  resize (width);
  check (gtk_picture_get_paintable (picture) == GDK_PAINTABLE (large.get ()));
  d.set_monitor (bind_target ({ DT_COLORSPACE_LIN_REC2020, "",
                                DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 }));
  g_autoptr (GdkColorState) wide = gdk_color_state_get_rec2100_linear ();
  check (gdk_color_state_equal (
      gdk_texture_get_color_state (frame ("a.ppm", false)), wide));
  send ("key Right");
  check (gdk_color_state_equal (
      gdk_texture_get_color_state (frame ("b.ppm", true)), wide));
  send ("key Escape");
  wait ([&] { return d.view () == "lighttable" && !d.busy (); });
  check (browse.selection () == std::set{ page.cell (1).id }
         && browse.anchor () == page.cell (0).id);
}
