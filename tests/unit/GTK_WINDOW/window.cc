/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/bauhaus/controls.h"
#include "ui/dtgtk/paint.hpp"
#include "ui/gui/workspace.hpp"

#include <cstring>
#include <link.h>
#include <string>

using namespace dt;

static void
_send (const std::string &sequence)
{
  const auto command
      = "xdotool search --onlyvisible --name ^dt-window$ " + sequence;
  int status;
  if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr, &status,
                                  nullptr)
      || status)
    g_error ("could not replay %s", sequence.c_str ());
}

static int
_gtk3 (dl_phdr_info *module, size_t, void *)
{
  return std::strstr (module->dlpi_name, "libgtk-3.so")
         || std::strstr (module->dlpi_name, "libgdk-3.so");
}

int
main ()
{
  auto *app = gtk_application_new ("org.darktable.test.window",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  auto *window = open_window (app, "dt-window");
  gtk_window_set_decorated (window, false);
  gtk_window_set_default_size (window, 520, 340);

  int painted_width = 0;
  auto *canvas
      = drawing_area ("fixed frame", 160, 100,
                      [&] (const paint_context &ctx)
                        {
                          painted_width = ctx.width;
                          cairo_set_source_rgb (ctx.cr, .1, .1, .1);
                          cairo_paint (ctx.cr);
                          cairo_set_source_rgb (ctx.cr, .8, .6, .2);
                          cairo_rectangle (ctx.cr, (ctx.width - 120) / 2.,
                                           (ctx.height - 80) / 2., 120, 80);
                          cairo_fill (ctx.cr);
                        });
  const auto layout = show_workspace (window, canvas);
  layout.show_sidebar (layout.left, false);
  double value = 0, previous = 0;
  int edits = 0, undos = 0;
  auto *slider = bauhaus::slider ("exposure", { -4, 4, .1, 0, 2 }, value,
                                  [&] (drag_phase phase, double next)
                                    {
                                      if (phase == drag_phase::begin)
                                        previous = value;
                                      if (phase == drag_phase::end)
                                        ++edits;
                                      value = next;
                                    });
  gtk_box_append (layout.right, slider);
  bind_input (GTK_WIDGET (window),
              { .key = [&] (guint key, GdkModifierType mods)
                  {
                    if (key != GDK_KEY_z || mods != GDK_CONTROL_MASK)
                      return false;
                    value = previous;
                    bauhaus::set_value (slider, value);
                    ++undos;
                    return true;
                  } });

  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (canvas);
  _send ("windowfocus --sync");
  while (!gtk_window_is_active (window))
    g_main_context_iteration (nullptr, true);

  graphene_rect_t bounds;
  if (!gtk_widget_compute_bounds (bauhaus::track (slider), GTK_WIDGET (window),
                                  &bounds))
    return 2;
  const int scale = gtk_widget_get_scale_factor (canvas);
  auto move = [&] (double fraction)
    {
      const int x = scale * (bounds.origin.x + fraction * bounds.size.width);
      const int y = scale * (bounds.origin.y + .5 * bounds.size.height);
      return "mousemove --window %1 " + std::to_string (x) + " "
             + std::to_string (y);
    };
  _send (move (.5) + " mousedown 1 " + move (.75) + " mouseup 1");
  while (!edits)
    g_main_context_iteration (nullptr, true);
  if (edits != 1 || previous != 0 || value <= 1)
    return 3;
  _send ("key ctrl+z");
  while (!undos)
    g_main_context_iteration (nullptr, true);
  if (undos != 1 || value != 0
      || gtk_spin_button_get_value (bauhaus::entry (slider)) != 0)
    return 4;

  const int initial = painted_width;
  _send ("windowsize %1 " + std::to_string (600 * scale) + " "
         + std::to_string (380 * scale));
  while (painted_width == initial)
    g_main_context_iteration (nullptr, true);
  if (initial <= 0 || painted_width < initial || edits != 1
      || dl_iterate_phdr (_gtk3, nullptr))
    return 5;

  bool late = false;
  next_frame (canvas, [&] { late = true; });
  gtk_window_close (window);
  while (g_main_context_iteration (nullptr, false))
    {
    }
  if (gtk_application_get_windows (app) || late || edits != 1 || undos != 1)
    return 6;
  g_object_unref (app);
}
