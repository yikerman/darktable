/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_presets.h"
#include "ops/demosaic/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

#include <format>

using namespace dt;
using namespace dt::cases;
using enum reconstruction;

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.sensor.switch", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  const auto left = paths.output / "bayer.dng",
             right = paths.output / "fuji.dng";
  write_mosaic (left, false);
  write_mosaic (right, true);
  auto source = prepare_import (left);
  auto edited = *source.defaults;
  auto &row = step<demosaic_settings> (edited);
  row.params = demosaic_settings{ .method = rcd_dual, .dual_threshold = .61f };
  source.defaults = valid (edited);
  const auto ids = import_photos (
      d.store (), d.events (), std::array{ source, prepare_import (right) });
  auto &browse = d.browse ();
  const auto select = [&] (version_id id)
    {
      wait ([&] { return !d.busy () && browse.size () == 2; });
      check (browse.select ({ browse.generation (), id }));
    };
  select (ids[0]);
  check (d.panels ().reveal ("styles"));
  auto *styles = d.panels ().widget ("styles");
  wait ([&] { return button (styles, "create..."); });
  click (styles, "create...");
  const auto style_selection = [&] (bool expected)
    {
      wait ([] { return window ("create style"); });
      auto *dialog = GTK_WIDGET (window ("create style"));
      auto *include
          = find (dialog,
                  [] (GtkWidget *w)
                    {
                      return GTK_IS_CHECK_BUTTON (w)
                             && !g_strcmp0 (gtk_check_button_get_label (
                                                GTK_CHECK_BUTTON (w)),
                                            "demosaic");
                    });
      check (include
             && gtk_check_button_get_active (GTK_CHECK_BUTTON (include))
                    == expected);
      click (dialog, "cancel");
      wait ([&] { return !window ("create style") && !d.busy (); });
    };
  style_selection (true);

  check (d.shortcut (GDK_KEY_c, GDK_CONTROL_MASK));
  select (ids[1]);
  const auto read = [&] { return read_document (d.store (), ids[1]).root; };
  const auto before = read ();
  check (d.shortcut (GDK_KEY_v, GDK_CONTROL_MASK));
  const auto pasted = read ();
  check (
      step<demosaic_settings> (*pasted).params.as<demosaic_settings> ().method
      == markesteijn_dual);
  check (d.run ("catalog/undo") && *read () == *before);
  check (d.run ("catalog/redo") && *read () == *pasted);
  check (d.run ("catalog/undo") && *read () == *before);

  save_preset (d.store (), "dual",
               capture_preset (source.defaults, row.id,
                               { "method", "dual_threshold" }, false),
               {}, { .automatic = true });
  wait ([&] { return !d.busy (); });
  check (d.open (ids[1]));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  check (d.run ("history/create style from history"));
  style_selection (false);
  auto &editor = d.editor ()->current ()->document.editor;
  auto &panels = *d.editor ()->panels ();
  const auto initial = editor.current ();
  const auto id = step<demosaic_settings> (*initial).id;
  auto *host = GTK_WIDGET (d.window ());
  const int scale = gtk_widget_get_scale_factor (host);
  send (std::format ("windowsize %1 {} {}", 1240 * scale, 930 * scale));
  wait ([&] { return gtk_widget_get_height (host) >= 900; });
  check (panels.focus (id));
  auto *chooser = panels.control (id);
  wait ([&] { return gtk_widget_get_mapped (chooser); });
  gtk_test_widget_wait_for_draw (chooser);
  float x, y;
  wait (
      [&]
        {
          graphene_rect_t bounds;
          check (gtk_widget_compute_bounds (chooser, host, &bounds));
          x = bounds.origin.x + bounds.size.width / 2;
          y = bounds.origin.y + bounds.size.height / 2;
          auto *hit = gtk_widget_pick (host, x, y, GTK_PICK_DEFAULT);
          return hit
                 && (hit == chooser || gtk_widget_is_ancestor (hit, chooser));
        });
  send (std::format ("windowfocus --sync mousemove --window %1 {} {} keydown "
                     "Control_L click 1",
                     int (x * scale), int (y * scale)));
  wait (
      [&]
        {
          return find (
              chooser, [] (GtkWidget *w)
                { return GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w); });
        });
  send ("click 1 keyup Control_L");
  const auto current
      = [&] { return editor.control (id)->params.as<demosaic_settings> (); };
  wait ([&] { return current ().method == markesteijn_dual; });
  check (current ().dual_threshold == .2f);
  check (d.run ("undo") && editor.current () == initial);
  check (panels.preset (id, "dual") && current ().method == markesteijn_dual
         && current ().dual_threshold == .61f);
  d.close ();
  wait ([&] { return !d.window (); });
  check (
      step<demosaic_settings> (*read ()).params.as<demosaic_settings> ().method
      == markesteijn_dual);
}
