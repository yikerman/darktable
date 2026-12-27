/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "ops/toneequal/panel.hpp"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"
#include "ui/libs/file_jobs.hpp"

#include <cmath>
#include <format>

using namespace dt;
using namespace dt::cases;
using namespace dt::ops;

int
main ()
{
  profile paths;
  gtk_init ();
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  auto *app = gtk_application_new ("org.darktable.test.toneequal",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  {
    desktop d (app, paths.database);
    const auto file = paths.home / "a.tif";
    write_chart (file);
    import_files (d, { file });
    wait ([&] { return !d.busy () && d.browse ().size () == 1; }, 10);
    const auto photo = d.browse ().page (0, 1).rows.front ().id;
    check (d.open (photo));
    wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); },
          10);
    auto *room = d.editor ();
    check (room->add_operation ("toneequal"));
    auto image = room->current ();
    auto &editor = image->document.editor;
    const auto id = editor.current ()->stack.back ().id;
    const auto settings = [&]
      {
        return present (find_instance (*editor.current (), id))
            .params.as<toneequal_settings> ();
      };
    auto *panels = room->panels ();
    check (panels->focus (id));
    auto *dark = panels->field (id, "noise");
    auto *bright = panels->field (id, "speculars");
    check (dark && bright);
    auto *tabs
        = GTK_NOTEBOOK (gtk_widget_get_ancestor (dark, GTK_TYPE_NOTEBOOK));
    check (tabs && gtk_notebook_get_n_pages (tabs) == 3);
    auto *widget = gtk_widget_get_parent (GTK_WIDGET (tabs));
    auto *advanced = gtk_notebook_get_nth_page (tabs, 1);
    auto *area = gtk_widget_get_first_child (advanced);
    gtk_test_accessible_assert_property (GTK_ACCESSIBLE (area),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "tone equalizer graph");
    gtk_notebook_set_current_page (tabs, 1);
    send ("windowfocus --sync windowsize %1 1240 930");
    wait (
        [&]
          {
            return gtk_widget_get_mapped (area)
                   && gtk_widget_get_width (area) > 0 && !d.busy ()
                   && gtk_widget_get_height (GTK_WIDGET (d.window ())) >= 900;
          });
    shortcuts::store (
        d, { { { inputs::kind::key, GDK_KEY_F8 },
               { "noise", "toneequal", shortcut_effect::up } },
             { { inputs::kind::key, GDK_KEY_F9 },
               { "speculars", "toneequal", shortcut_effect::down } } });
    send ("key F8 key F9");
    wait (
        [&]
          {
            return settings ().bands[0] > 0 && settings ().bands[8] < 0
                   && !editor.dragging ();
          });
    const auto initial = settings ();
    for (int i = 1; i < 8; ++i)
      check (initial.bands[i] == 0);
    check (std::abs (gtk_spin_button_get_value (bauhaus::entry (dark))
                     - initial.bands[0])
           < 1e-6);
    check (std::abs (gtk_spin_button_get_value (bauhaus::entry (bright))
                     - initial.bands[8])
           < 1e-6);
    check (d.run ("undo") && settings ().bands[8] == 0
           && settings ().bands[0] == initial.bands[0]);
    check (d.run ("redo") && settings () == initial);
    check (gtk_widget_grab_focus (area));
    gtk_test_widget_wait_for_draw (area);
    const auto move = [&] (double dy)
      {
        graphene_point_t from{ float (gtk_widget_get_width (area) / 2),
                               float (gtk_widget_get_height (area) / 2 + dy) },
            to{};
        check (gtk_widget_compute_point (area, GTK_WIDGET (d.window ()), &from,
                                         &to));
        const auto scale = gtk_widget_get_scale_factor (area);
        if (to.x * scale > 1200)
          send (std::format ("windowmove -- %1 {} 0",
                             1000 - int (to.x * scale)));
        send (std::format ("mousemove --window %1 {} {}",
                           std::lround (to.x * scale),
                           std::lround (to.y * scale)));
      };
    move (0);
    send ("mousedown 1");
    wait ([&] { return editor.dragging ().has_value (); });
    move (-32);
    wait ([&] { return settings ().bands[4] > .25f; });
    send ("mouseup 1");
    wait ([&] { return !editor.dragging (); });
    check (d.run ("undo") && settings () == initial);
    move (0);
    send ("mousedown 1");
    wait ([&] { return editor.dragging ().has_value (); });
    move (35);
    wait ([&] { return settings ().bands[4] < -.25f; });
    send ("key Escape mouseup 1");
    wait ([&] { return !editor.dragging (); });
    check (settings () == initial);
    send ("click --repeat 2 --delay 90 1");
    wait ([&] { return settings ().bands == toneequal_settings{}.bands; });
    auto *wand = gtk_widget_get_last_child (
        gtk_widget_get_parent (panels->field (id, "exposure_boost")));
    toneequal_preview (widget, toneequal_reading{ .low = -6, .high = 0 });
    g_signal_emit_by_name (wand, "clicked");
    check (settings ().exposure_boost == -1);
    toneequal_preview (widget, {});
    check (panels->reset (id) && settings () == toneequal_settings{});
    auto *mask = GTK_TOGGLE_BUTTON (
        gtk_widget_get_last_child (gtk_widget_get_last_child (widget)));
    gtk_toggle_button_set_active (mask, true);
    render_options options;
    adjust_view (room->canvas (), options);
    check (options.through == id
           && options.view
                  == view_of<toneequal_settings> (id, toneequal_view{ true }));
    gtk_toggle_button_set_active (mask, false);
    gtk_notebook_set_current_page (tabs, 2);
    for (int k = 0; k < 5; ++k)
      {
        toneequal_settings p{ .details = toneequal_filter (k),
                              .iterations = 3 };
        check (image->actions.send (editor.id (), replace_settings{ id, p })
               == action_result::changed);
        check (gtk_widget_get_visible (panels->field (id, "blending"))
               == (k != 0));
        check (gtk_widget_get_visible (gtk_widget_get_parent (
                   panels->field (id, "contrast_boost")))
               == (k == 2 || k == 4));
        check (d.run ("undo") && settings () == toneequal_settings{});
      }
    wait ([&] { return !d.busy (); });
    std::function<void (float)> report{};
    toneequal_preview (
        widget, toneequal_reading{ .low = -7, .high = -1 },
        [&] (point_in<space::input>, std::function<void (float)> callback)
          { report = std::move (callback); });
    send ("mousemove --window %1 610 410");
    wait ([&] { return bool (report); });
    report (-4);
    send ("click 4");
    wait ([&] { return settings ().bands[4] > .2f; });
    check (d.run ("undo") && settings () == toneequal_settings{});
    auto *menu = panels->menu (id);
    check (menu);
    auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (menu));
    for (int i = 0; i < g_menu_model_get_n_items (model); ++i)
      {
        g_autofree char *label = nullptr;
        if (g_menu_model_get_item_attribute (model, i, G_MENU_ATTRIBUTE_LABEL,
                                             "s", &label)
            && std::string_view (label) == "relight: fill-in")
          {
            check (gtk_widget_activate_action (
                GTK_WIDGET (menu), "prompt.activate", "u", guint (i)));
            break;
          }
      }
    const auto committed = settings ();
    check (committed.bands[4] == 1.33f);
    auto held = gtk::hold (widget);
    d.show ("lighttable");
    wait ([&] { return !d.editor () && !d.busy (); }, 10);
    report (0);
    toneequal_preview (held.get (), toneequal_reading{ .low = -2, .high = 1 });
    g_signal_emit_by_name (wand, "clicked");
    check (settings () == committed);
    check (d.open (photo));
    wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); },
          10);
    const auto snapshot = d.editor ()->current ()->document.editor.current ();
    check (present (find_instance (*snapshot, id))
               .params.as<toneequal_settings> ()
           == committed);
    d.close ();
    wait ([&] { return !d.window (); });
  }
  g_object_unref (app);
}
