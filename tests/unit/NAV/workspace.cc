/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/DESK/desktop.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/desktop/theme.h"
#include "ui/libs/file_jobs.hpp"

using namespace dt;

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  auto *app = gtk_application_new ("org.darktable.test.navigation",
                                   G_APPLICATION_NON_UNIQUE);
  if (!g_application_register (G_APPLICATION (app), nullptr, nullptr))
    return 1;
  if (!apply_theme (gdk_display_get_default ()).empty ())
    return 2;
  const auto a = paths.home / "a.tif", b = paths.home / "b.dng";
  cases::write_chart (a);
  cases::write_sensor (b, { input_kind::bayer }, [] (int x, int y)
                         { return x > 30 && y > 30 ? 1.f : .015625f; });
  {
    cases::desktop library (app, paths.database);
    const auto rate = [&] (const char *action) { library.run (action); };
    const auto wait = [&]
      {
        while (library.busy ())
          g_main_context_iteration (nullptr, true);
        if (library.editor () && !library.editor ()->error ().empty ())
          g_error ("%s", library.editor ()->error ().c_str ());
      };
    import_files (library, { a, b });
    wait ();
    auto &browse = library.browse ();
    if (browse.size () != 2
        || library.table ()->rows ()[0].filename != "a.tif")
      return 4;
    library.filter ({ .hide_rejected = true });
    const auto page = browse.page (0, 2);
    browse.select (page.cell (0));
    rate ("rate/reject");
    if (browse.size () != 1 || browse.anchor () != page.cell (1).id)
      return 5;
    library.filter ({});
    browse.select ({ browse.generation (), page.cell (0).id });
    wait ();
    if (!library.table ()->rows ()[0].rejected
        || library.table ()->rows ()[1].rejected)
      return 6;
    rate ("rate/4");
    browse.select ({ browse.generation (), page.cell (1).id });
    auto *picture = library.table ()->picture (page.cell (1).id);
    gtk_test_widget_wait_for_draw (GTK_WIDGET (picture));
    graphene_rect_t bounds;
    if (!gtk_widget_compute_bounds (GTK_WIDGET (picture),
                                    GTK_WIDGET (library.window ()), &bounds))
      return 7;
    const auto scale = gtk_widget_get_scale_factor (GTK_WIDGET (picture));
    const auto command
        = "xdotool search --onlyvisible --name ^darktable$ windowfocus --sync "
          "mousemove --window %1 "
          + std::to_string (int ((bounds.origin.x + 20) * scale)) + " "
          + std::to_string (int ((bounds.origin.y + 20) * scale))
          + " click --repeat 2 1";
    int status;
    if (!g_spawn_command_line_sync (command.c_str (), nullptr, nullptr,
                                    &status, nullptr)
        || status)
      return 18;
    while (!library.editor ())
      g_main_context_iteration (nullptr, true);
    wait ();
    auto selected = library.editor ()->current ();
    if (selected->document.version ().id != page.cell (1).id)
      return 8;
    const auto root = selected->document.editor.current ();
    auto *control = library.editor ()->exposure_slider (
        cases::step<exposure_settings> (*root).id);
    if (!control)
      return 9;
    gtk_spin_button_spin (bauhaus::entry (control), GTK_SPIN_STEP_FORWARD, .1);
    wait ();
    if (!selected->document.dirty ())
      return 10;
    selected->actions.send (selected->document.editor.id (), undo{});
    if (selected->document.editor.current () != root
        || selected->document.dirty ())
      return 11;
    if (!library.show ("lighttable"))
      return 12;
    wait ();
    if (browse.anchor () != page.cell (1).id
        || !library.table ()->picture (*browse.anchor ()))
      return 13;
    if (!library.open (page.cell (0).id))
      return 14;
    wait ();
    if (!library.open (page.cell (1).id))
      return 15;
    wait ();
    if (library.editor ()->current ()->document.version ().id
        != page.cell (1).id)
      return 16;
    gtk_window_close (library.window ());
    while (g_main_context_iteration (nullptr, false))
      {
      }
  }
  if (gtk_application_get_windows (app))
    return 17;
  g_object_unref (app);
}
