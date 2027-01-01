/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/camera.hpp"
#include "ui/views/inspection.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <vector>

using namespace dt;
using namespace dt::cases;

namespace
{
// the tallest bar of a neutral patch crosses the middle of the graph
int
_peak (GtkWidget *graph)
{
  gtk_test_widget_wait_for_draw (graph);
  const int w = gtk_widget_get_width (graph),
            h = gtk_widget_get_height (graph);
  g_autoptr (GdkPaintable) paint = gtk_widget_paintable_new (graph);
  auto *shot = gtk_snapshot_new ();
  gdk_paintable_snapshot (paint, GDK_SNAPSHOT (shot), w, h);
  g_autoptr (GskRenderNode) node = gtk_snapshot_free_to_node (shot);
  check (node);
  auto *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, w, 1);
  auto *cr = cairo_create (surface);
  cairo_translate (cr, 0, -h / 2);
  gsk_render_node_draw (node, cr);
  cairo_destroy (cr);
  cairo_surface_flush (surface);
  const auto *row = cairo_image_surface_get_data (surface);
  int peak = 0, largest = 0;
  for (int x = 0; x < w; ++x)
    {
      const auto *p = row + 4 * x;
      const int light = p[0] + p[1] + p[2];
      if (light > largest)
        {
          largest = light;
          peak = x;
        }
    }
  cairo_surface_destroy (surface);
  return std::lround (255 * (peak + .5) / w);
}
}

int
main ()
{
  profile paths;
  const auto input = paths.home / "gray.ppm";
  std::ofstream (input) << "P3\n1 1\n65535\n30235 30235 30235\n";
  auto source = std::make_shared<camera::test::state> ();
  source->image
      = [gray = pinned_source::read (input).value ()] (const auto &, bool)
    { return gray; };
  const auto devices = handoff_part ({}, camera::test::simulated (source));
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  check (std::ranges::count (parts, &dt::parts::handoff) == 1);
  std::ranges::replace (parts, &dt::parts::handoff, &devices);
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.tetherscope", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  settings_store settings (paths.config / "desktop.ini");
  settings.override ("ui/welcomed=1");
  settings.override ("backup/days=0");
  settings.set_text ("session", "base_directory_pattern",
                     paths.output.string ());
  settings.set_text ("ui_last", "display_profile_source", "xatom");
  settings.set (inspection::mode, 2);
  desk d (app, { paths.database, settings, parts });
  wait ([&] { return !d.busy (); });
  auto *window = GTK_WIDGET (d.window ());
  auto press = [&] (const char *name)
    {
      wait (
          [&]
            {
              auto *b = button (window, name);
              return b && gtk_widget_is_sensitive (b);
            });
      click (window, name);
    };
  check (d.panels ().reveal ("import"));
  press ("detect cameras");
  press ("mount camera");
  press ("tethered shoot");
  wait ([&] { return d.view () == "tethering" && !d.busy (); });
  check (d.panels ().reveal ("camera"));
  auto *graph = d.panels ().widget ("camera_scope");
  check (graph && gtk_widget_get_mapped (graph));
  check (d.output ().device.settings.type == DT_COLORSPACE_LIN_REC709);
  const auto still
      = [&] { return std::abs (_peak (graph) - (30235 * 255 / 65535)) <= 1; };
  press ("capture");
  wait ([&] { return source->downloaded == 1 && !d.busy () && still (); });
  constexpr auto toggle = "lib/live_view/toggle live view";
  check (d.run (toggle));
  wait ([&] { return source->frames && source->finder && !still (); });
  check (d.run (toggle));
  wait ([&] { return !source->finder && !d.busy () && still (); });
  check (source->opened == 1 && source->clicks == 1
         && source->downloaded == 1);
}
