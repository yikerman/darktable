/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/masks/options.hpp"

using namespace dt;
using namespace dt::cases;

int
main ()
{
  cases::profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.mask.hosts", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  int status;
  check (g_spawn_command_line_sync ("xdotool mousemove 1258 570", nullptr,
                                    nullptr, &status, nullptr)
         && !status);
  const auto config = paths.home / "desktop.ini",
             file = paths.output / "sample.tif";
  write_chart (file);
  version_id id{};
  constexpr instance_id a{ 4 }, b{ 8 };
  {
    catalog_store store (paths.database);
    edit_events events;
    id = import_source (store, events, file);
    auto saved = document_session::open (store, id);
    auto image = *saved.editor.current ();
    image.stack
        = { { a, exposure_settings{ 0 } }, { b, exposure_settings{ 1 } } };
    image.stack[0].name = "sky";
    image.stack[1].name = "road";
    saved.editor.apply (cases::valid (image));
    check (saved.save (store, events));
  }
  for (bool restart : { false, true })
    {
      desktop d (app, paths.database, config,
                 [] (settings_store &settings)
                   {
                     settings.override ("layout/maximized=0");
                     settings.override ("layout/width=900");
                     settings.override ("layout/height=460");
                   });
      wait ([&] { return !d.busy (); });
      check (d.open (id));
      wait (
          [&]
            { return d.editor () && d.editor ()->current () && !d.busy (); });
      auto &room = *d.editor ();
      auto &session = room.current ()->document.editor;
      auto initial = session.current ();
      auto *window = GTK_WIDGET (d.window ());
      auto get = [&] (const char *name)
        {
          return find (window,
                       [&] (GtkWidget *w)
                         {
                           return !g_strcmp0 (gtk_widget_get_name (w), name)
                                  && gtk_widget_get_mapped (w);
                         });
        };
      auto view = [&] (auto placement)
        {
          d.settings ().set (masks::position, int (placement));
          room.configure_masks ();
        };
      auto module = [&] (const char *title)
        {
          wait (
              [&]
                {
                  auto *label = get ("mask-module");
                  return label
                         && std::string_view (
                                gtk_label_get_text (GTK_LABEL (label)))
                                .contains (title);
                });
        };
      auto *canvas = room.canvas ();
      wait ([&] { return gtk_widget_get_width (canvas) > 0; });
      auto dock = [&] { return get ("masks-docked-panel"); };
      auto panel = [&] { return get ("mask-panel"); };
      check (room.panels ()->focus (a));
      if (restart)
        {
          wait ([&] { return dock () && panel (); });
          module ("sky");
          check (gtk_widget_get_parent (dock ()) == room.widget ());
          check (gtk_widget_get_first_child (room.widget ()) == dock ());
          continue;
        }
      int full = gtk_widget_get_width (canvas);
      view (masks::placement::utility);
      wait (
          [&]
            {
              return panel () && d.panels ().widget ("masks")
                     && gtk_widget_is_ancestor (panel (),
                                                d.panels ().widget ("masks"));
            });
      auto *same = panel ();
      module ("sky");
      check (room.panels ()->focus (b));
      module ("road");
      view (masks::placement::canvas);
      wait (
          [&]
            {
              return dock () && panel () == same
                     && gtk_widget_is_ancestor (panel (), dock ());
            });
      check (gtk_widget_get_width (canvas) == full);
      check (GTK_IS_OVERLAY (gtk_widget_get_parent (dock ())));
      g_signal_emit_by_name (get ("fold-masks"), "clicked");
      wait (
          [&]
            {
              return !dock () && get ("mask-pin-left")
                     && get ("mask-pin-right");
            });
      g_signal_emit_by_name (get ("mask-pin-left"), "clicked");
      wait ([&] { return dock () && panel (); });
      check (gtk_widget_get_halign (dock ()) == GTK_ALIGN_START);
      d.settings ().set (masks::always, true);
      room.configure_masks ();
      wait (
          [&]
            {
              return dock ()
                     && gtk_widget_get_parent (dock ()) == room.widget ()
                     && gtk_widget_get_width (canvas) < full;
            });
      check (gtk_widget_get_first_child (room.widget ()) == dock ());
      check (room.panels ()->focus (a));
      module ("sky");
      check (get ("masks-split"));
      gtk_test_widget_wait_for_draw (window);
      d.hide_all (true);
      gtk_test_widget_wait_for_draw (window);
      check (dock ());
      d.hide_all (false);
      gtk_test_widget_wait_for_draw (window);
      d.show_side (panel_side::left, false);
      wait ([&] { return !dock (); });
      gtk_test_widget_wait_for_draw (window);
      d.show_side (panel_side::left, true);
      wait ([&] { return dock (); });
      check (session.current () == initial);
      gtk_test_widget_wait_for_draw (window);
      d.settings ().save ();
      check (d.show ("lighttable"));
      wait ([&] { return !d.busy (); });
    }
}
