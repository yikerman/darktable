/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/hotpixels/panel.hpp"
#include "ops/hotpixels/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/views/darkroom.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <source_location>

using namespace dt;
using namespace dt::ops;

static void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    {
      std::cerr << at.file_name () << ':' << at.line () << '\n';
      std::exit (1);
    }
}

int
main ()
{
  cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.hotpixels",
                                   G_APPLICATION_NON_UNIQUE);
  _check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  {
    catalog_store store (paths.database);
    edit_events events;
    work_queue workers{ 2 };
    const auto raw = paths.home / "raw.dng";
    const auto rgb = paths.home / "rgb.ppm";
    cases::write_mosaic (raw, false);
    std::ofstream (rgb, std::ios::binary) << "P6\n2 2\n255\nabcdefghijkl";
    const auto imported = import_photos (
        store, events,
        std::array{ prepare_import (raw), prepare_import (rgb) });
    darkroom room (app, store, events, workers);
    const auto wait = [&]
      {
        while (room.busy ())
          g_main_context_iteration (nullptr, true);
        _check (room.error ().empty ());
      };
    _check (room.open (imported[0]));
    wait ();
    _check (room.add_operation ("hotpixels"));
    wait ();
    const auto current
        = [&] { return room.current ()->document.editor.current (); };
    const auto first = current ();
    const auto item = std::ranges::find_if (
        first->stack,
        [] (const instance &i) { return i.params.is<hotpixels_settings> (); });
    _check (item != first->stack.end ());
    const auto id = item->id;
    const auto settings = [&]
      {
        return find_instance (*current (), id)
            ->params.as<hotpixels_settings> ();
      };
    const auto field = [&] (const char *key)
      {
        auto *widget = room.panels ()->field (id, key);
        _check (widget);
        return widget;
      };
    const auto slider = [&] (const char *key)
      { return gtk_spin_button_get_value (bauhaus::entry (field (key))); };
    const auto label = [&]
      {
        auto *row = gtk_widget_get_parent (field ("markfixed"));
        return GTK_LABEL (gtk_widget_get_last_child (row));
      };
    const auto label_text = [] (GtkLabel *used)
      { return std::string_view (gtk_label_get_text (used)); };

    _check (settings () == hotpixels_settings{});
    _check (bauhaus::visible_limits (field ("threshold")).digits == 4);
    _check (bauhaus::visible_limits (field ("strength")).digits == 4);
    auto *permissive = GTK_CHECK_BUTTON (field ("permissive"));
    auto *mark = GTK_CHECK_BUTTON (field ("markfixed"));
    auto *panel = gtk_widget_get_parent (field ("threshold"));
    gtk_check_button_set_active (permissive, true);
    gtk_check_button_set_active (mark, true);
    wait ();
    _check (settings ().permissive && settings ().markfixed);
    hotpixels_reading (panel, 1);
    _check (label_text (label ()) == "fixed 1 pixel");
    hotpixels_reading (panel, 3);
    _check (label_text (label ()) == "fixed 3 pixels");

    const hotpixels_settings kept{ .strength = .5f,
                                   .threshold = .125f,
                                   .markfixed = true,
                                   .permissive = true };
    save_preset (
        store, "check",
        { kept, { "strength", "threshold", "markfixed", "permissive" } });
    _check (room.panels ()->preset (id, "check"));
    wait ();
    _check (settings () == kept && slider ("threshold") == .125
            && slider ("strength") == .5
            && label_text (label ()) == "fixed 0 pixels");
    _check (room.panels ()->reset (id));
    wait ();
    _check (settings () == hotpixels_settings{}
            && !gtk_check_button_get_active (mark)
            && !gtk_check_button_get_active (permissive)
            && slider ("strength") == .25);
    auto &document = *room.current ();
    _check (document.actions.send (document.document.editor.id (), undo{})
            == action_result::changed);
    wait ();
    _check (settings () == kept && gtk_check_button_get_active (mark)
            && gtk_check_button_get_active (permissive)
            && slider ("threshold") == .125);
    _check (room.save ());

    auto old_panel = gtk::hold (panel);
    auto old_label = gtk::hold (label ());
    auto old_mark = gtk::hold (mark);
    hotpixels_reading (old_panel.get (), 3);
    _check (room.open (imported[1]));
    wait ();
    _check (current ()->input.kind == input_kind::rgb
            && !room.add_operation ("hotpixels"));
    _check (label_text (old_label.get ()).empty ());
    hotpixels_reading (old_panel.get (), 7);
    _check (label_text (old_label.get ()).empty ());
    auto notice = gtk::hold (hotpixels_unavailable ());
    _check (label_text (GTK_LABEL (notice.get ()))
            == "hot pixel correction\nonly works for raw images.");

    _check (room.open (imported[0]));
    wait ();
    _check (settings () == kept && label_text (label ()) == "fixed 0 pixels");
    gtk_check_button_set_active (old_mark.get (), false);
    _check (settings () == kept);
  }
  g_object_unref (app);
}
