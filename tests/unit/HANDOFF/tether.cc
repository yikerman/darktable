/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/camera.hpp"

using namespace dt;
using namespace dt::cases;
using namespace std::chrono_literals;

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.shoot", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  auto source = std::make_shared<camera::test::state> ();
  auto provider = camera::test::simulated (source);
  std::atomic<int> attempts = 0;
  provider.detect = [&] (std::stop_token)
    {
      if (!attempts++)
        return std::vector<camera::address>{};
      return std::vector{ camera::test::where };
    };
  const auto devices = handoff_part ({}, provider);
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &devices);
  settings_store config (paths.config / "darktable" / "desktop-gtk4.ini");
  config.override ("ui/welcomed=1");
  config.override ("backup/days=0");
  {
    desk d (app, { paths.database, config, parts });
    auto *window = GTK_WIDGET (d.window ());
    wait ([&] { return !d.busy (); });
    check (!attempts && !source->opened);
    const auto tether = d.actions ().match ({ GDK_KEY_t }, d.view ());
    check (tether && tether->name == "view/tethering"
           && !d.show ("tethering"));
    check (d.view () == "lighttable" && !attempts);
    check (d.panels ().reveal ("import"));
    auto ready = [&] (const char *name)
      {
        auto *w = button (window, name);
        return w && gtk_widget_is_sensitive (w);
      };
    auto press = [&] (const char *name)
      {
        wait ([&] { return ready (name); });
        click (window, name);
      };
    press ("detect cameras");
    wait ([&] { return attempts == 1 && posted (d, "no camera detected"); });
    check (!source->opened && !d.show ("tethering"));
    press ("detect cameras");
    press ("mount camera");
    press ("tethered shoot");
    wait ([&] { return d.view () == "tethering"; });
    check (d.panels ().reveal ("camera"));
    wait ([&] { return ready ("capture"); });
    check (source->opened == 1 && attempts == 2);
    auto *tools = d.view_tools ();
    check (tools && d.panels ().widget ("filmstrip"));
    find (tools,
          [] (GtkWidget *child)
            {
              if (GTK_IS_EXPANDER (child))
                gtk_expander_set_expanded (GTK_EXPANDER (child), true);
              return false;
            });
    gtk_test_widget_wait_for_draw (tools);
    auto *scroll = GTK_SCROLLED_WINDOW (
        gtk_widget_get_ancestor (tools, GTK_TYPE_SCROLLED_WINDOW));
    auto *width = gtk_scrolled_window_get_hadjustment (scroll);
    check (gtk_adjustment_get_upper (width)
           <= gtk_adjustment_get_page_size (width));
    auto *capture = button (window, "capture");
    g_object_ref (capture);
    check (gtk_widget_grab_focus (capture));
    source->block_file = true;
    click (window, "capture");
    wait ([&] { return source->clicks == 1; });
    check (source->entered.try_acquire_for (1s));
    check (!gtk_widget_get_sensitive (capture));
    check (GTK_IS_DRAWING_AREA (gtk_window_get_focus (d.window ())));
    send ("windowfocus --sync key l");
    wait ([&] { return d.view () == "lighttable"; });
    g_signal_emit_by_name (capture, "clicked");
    g_object_unref (capture);
    check (d.panels ().reveal ("import"));
    press ("unmount camera");
    press ("mount camera");
    wait ([&] { return source->opened == 2 && ready ("tethered shoot"); });
    source->proceed.release ();
    wait ([&] { return d.browse ().size () == 1 && source->closed == 1; });
    check (source->clicks == 1 && source->downloaded == 1);
    check (d.show ("tethering"));
    check (d.panels ().reveal ("session"));
    wait ([&] { return ready ("browse"); });
    auto *directory = find (gtk_widget_get_parent (button (window, "browse")),
                            [] (GtkWidget *w) { return GTK_IS_ENTRY (w); });
    check (directory);
    gtk_editable_set_text (GTK_EDITABLE (directory), paths.output.c_str ());
    press ("browse");
    wait ([] { return cases::window ("directory"); });
    auto *dialog = GTK_WIDGET (cases::window ("directory"));
    // GTK 4.24 may finish constructing the path bar after it is destroyed
    wait (
        [&]
          {
            return find (dialog,
                         [&] (GtkWidget *w)
                           {
                             return GTK_IS_LABEL (w)
                                    && gtk_widget_get_mapped (w)
                                    && gtk_label_get_text (GTK_LABEL (w))
                                           == paths.output.filename ();
                           });
          });
    check (d.show ("lighttable"));
    wait ([] { return !cases::window ("directory"); });
    check (d.show ("tethering"));
    wait ([&] { return ready ("capture"); });
    source->stall = true;
    check (d.run ("lib/live_view/toggle live view"));
    wait ([&] { return source->frames == 1; });
    check (source->entered.try_acquire_for (1s));
    check (d.show ("lighttable"));
    check (d.show ("tethering"));
    source->proceed.release ();
    wait ([&] { return !source->finder || source->frames > 1; });
    check (!source->finder && source->frames == 1);
    wait ([&] { return !d.busy (); });
    source->lose_receipt = true;
    press ("capture");
    wait ([&] { return source->closed == 2 && !d.busy (); });
    check (source->clicks == 2
           && unresolved_handoffs (d.store ()).size () == 1);
    check (d.view () == "lighttable"
           && posted (d, "connection with camera lost")
           && !d.show ("tethering"));
  }
  {
    desk d (app, { paths.database, config, parts });
    wait ([&] { return !d.busy (); });
    check (posted (d, "camera/Simulated")
           && posted (d, "delivery outcome unknown"));
    check (d.browse ().size () == 1 && attempts == 2 && source->opened == 2
           && source->clicks == 2);
  }
}
